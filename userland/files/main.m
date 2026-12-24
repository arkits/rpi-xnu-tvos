/*
 * FilesTV: the shares of SMB servers (Windows, Samba, a NAS), to look at: folders, pictures, video, sound, text and PDF.
 * It only reads. tvOS has no SMB of its own; libsmb2 is built in (build-smb2.sh).
 *
 * The first screen has the server the app was built for (FILES_SERVER, see build.sh), those signed in to before, and those
 * that announce themselves by Bonjour. The user's name is kept in the preferences, the password in the keychain if
 * there is one (common/kit.m).
 */
#import <UIKit/UIKit.h>
#import "smb.h"
#import "find.h"
#import "viewer.h"
#import "../common/kit.h"
#import "../common/rows.h"

static void
behind(void (^work)(void))
{
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), work);
}

static void
front(void (^work)(void))
{
	dispatch_async(dispatch_get_main_queue(), work);
}

/* A folder of a share ("" is its top) */

@interface FolderController : RowsController
@property (nonatomic) SMBLogin *login;
@property (nonatomic) SMBShare *share;
@property (nonatomic, copy) NSString *path;
@property (nonatomic) BOOL loaded;
@end

@implementation FolderController

- (instancetype)initWithLogin:(SMBLogin *)login share:(SMBShare *)share path:(NSString *)path
{
	if ((self = [super initWithStyle:UITableViewStylePlain])) {
		self.login = login;
		self.share = share;
		self.path = path;
		self.title = path.length ? path.lastPathComponent : share.name;
	}
	return self;
}

- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	if (!self.loaded) {
		self.loaded = YES;
		[self load];
	}
}

- (void)load
{
	[self note:@"\u2026"];
	SMBShare *share = self.share;
	NSString *path = self.path;
	behind(^{
		NSError *e = nil;
		NSArray *items = [share list:path error:&e];
		front(^{ [self show:items error:e]; });
	});
}

- (void)show:(NSArray<SMBItem *> *)items error:(NSError *)e
{
	[self note:items.count ? nil : items ? @"This folder is empty." : e.localizedDescription];
	NSMutableArray<Row *> *rows = [NSMutableArray array];
	if (!items) {
		__weak FolderController *me = self;
		[rows addObject:row(@"arrow.clockwise", @"Try again", nil, ^{ [me load]; })];
	}
	NSDateFormatter *day = [NSDateFormatter new];
	day.dateStyle = NSDateFormatterMediumStyle;
	NSMutableDictionary<NSNumber *, NSMutableArray<NSString *> *> *same = [NSMutableDictionary dictionary];
	for (SMBItem *i in items) {
		NSString *full = self.path.length ? [NSString stringWithFormat:@"%@/%@", self.path, i.name] : i.name;
		FileKind kind = i.folder ? FileOther : file_kind(i.name);
		NSMutableArray *list = same[@(kind)] ?: (same[@(kind)] = [NSMutableArray array]);
		NSUInteger index = list.count;
		[list addObject:full];
		static NSString *const symbols[] = {[FileOther] = @"doc", [FileImage] = @"photo", [FileVideo] = @"film", [FileAudio] = @"music.note",
			[FileText] = @"doc.text", [FilePDF] = @"doc.richtext", [FileNoDecoder] = @"film"};
		__weak FolderController *me = self;
		[rows addObject:row(i.folder ? @"folder.fill" : symbols[kind], i.name,
		    i.folder ? nil : [NSString stringWithFormat:@"%@   %@", file_size(i.size), [day stringFromDate:i.modified]], ^{
			if (i.folder) {
				[me.navigationController pushViewController:[[FolderController alloc] initWithLogin:me.login share:me.share path:full]
				    animated:NO];
			} else {
				[me open:i kind:kind list:list at:index];
			}
		})];
	}
	self.sections = @[rows];
	[self.tableView reloadData];
}

- (void)open:(SMBItem *)i kind:(FileKind)kind list:(NSArray<NSString *> *)list at:(NSUInteger)index
{
	UIViewController *v = nil;
	switch (kind) {
	case FileImage:
		v = [[PictureController alloc] initWithLogin:self.login share:self.share.name paths:list at:index];
		break;
	case FileText:
	case FilePDF:
		v = [[DocumentController alloc] initWithLogin:self.login share:self.share.name path:list[index] pdf:kind == FilePDF];
		break;
	case FileVideo:
	case FileAudio:
		v = file_player(self.login, self.share.name, list, index, kind == FileAudio);
		break;
	case FileNoDecoder:
		say(self, i.name, [NSString stringWithFormat:@"tvOS has no decoder for %@ files. MP4 and MOV with H.264 play.",
		    i.name.pathExtension.uppercaseString]);
		return;
	case FileOther:
		say(self, i.name, [NSString stringWithFormat:@"%@\nThere is nothing here to show this kind of file.", file_size(i.size)]);
		return;
	}
	[self presentViewController:v animated:NO completion:nil];
}

@end

/* A server's shares */

@interface SharesController : RowsController
@end

@implementation SharesController

- (instancetype)initWithLogin:(SMBLogin *)login title:(NSString *)title shares:(NSArray<NSString *> *)shares
{
	if ((self = [super initWithStyle:UITableViewStylePlain])) {
		self.title = title;
		NSMutableArray *rows = [NSMutableArray array];
		__weak SharesController *me = self;
		for (NSString *s in shares) {
			[rows addObject:row(@"externaldrive.connected.to.line.below", s, nil, ^{
				[me.navigationController pushViewController:[[FolderController alloc] initWithLogin:login
				    share:[[SMBShare alloc] initWithLogin:login share:s] path:@""] animated:NO];
			})];
		}
		self.sections = @[rows];
	}
	return self;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	[self note:self.sections[0].count ? nil : @"This server shows no shares."];
}

@end

/* The servers */

@interface ServersController : RowsController
@property (nonatomic) NSArray<NSString *> *announced;
@property (nonatomic) BOOL looking, connecting;
@end

@implementation ServersController

- (instancetype)init
{
	if ((self = [super initWithStyle:UITableViewStyleGrouped])) {
		self.title = @"Files";
		self.headers = @[@"Servers", @"Found on the network", @" "];
	}
	return self;
}

- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	[self fill];
	[self look];
}

/* host -> {user, share}, as signed in to */
- (NSDictionary<NSString *, NSDictionary *> *)saved
{
	return [NSUserDefaults.standardUserDefaults dictionaryForKey:@"servers"] ?: @{};
}

- (void)save:(NSString *)host as:(NSDictionary *)what
{
	NSMutableDictionary *d = [[self saved] mutableCopy];
	d[host] = what;
	[NSUserDefaults.standardUserDefaults setObject:d forKey:@"servers"];
}

- (void)look
{
	if (self.looking) {
		return;
	}
	self.looking = YES;
	behind(^{
		NSArray *found = smb_servers(4);
		front(^{
			self.looking = NO;
			if (![found isEqual:self.announced]) {
				self.announced = found;
				[self fill];
			}
		});
	});
}

- (void)fill
{
	__weak ServersController *me = self;
	NSDictionary *saved = [self saved];
	NSMutableArray<Row *> *mine = [NSMutableArray array], *found = [NSMutableArray array];
	NSMutableArray<NSString *> *hosts = [[saved.allKeys sortedArrayUsingSelector:@selector(localizedStandardCompare:)] mutableCopy];
	NSDictionary *first = parse_smb([NSBundle.mainBundle objectForInfoDictionaryKey:@"DefaultServer"] ?: @"");
	if (first && !saved[first[@"host"]] && ![first[@"host"] isEqual:[NSUserDefaults.standardUserDefaults stringForKey:@"forgotten"]]) {
		[hosts insertObject:first[@"host"] atIndex:0];
	}
	for (NSString *host in hosts) {
		NSDictionary *s = saved[host] ?: first;
		Row *r = row(@"server.rack", host, saved[host] ? ([s[@"user"] length] ? s[@"user"] : @"guest") : nil, ^{ [me open:host with:s]; });
		r.options = ^{ [me ask:host with:s note:nil]; };
		[mine addObject:r];
	}
	for (NSString *name in self.announced) {
		BOOL known = NO;
		for (NSString *h in hosts) {
			known = known || same_server([h componentsSeparatedByString:@":"][0], name);
		}
		if (!known) {
			[found addObject:row(@"network", name, nil, ^{ [me open:name.lowercaseString with:nil]; })];
		}
	}
	NSMutableArray<Row *> *more = [NSMutableArray arrayWithObject:row(@"plus", @"Add a server\u2026", nil, ^{ [me ask:nil with:nil note:nil]; })];
	if (hosts.count) {
		[more addObject:row(@"pencil", @"Edit a server\u2026", nil, ^{
			if (hosts.count == 1) {
				mine[0].options();
			} else {
				choose(me, @"Which server?", hosts, ^(NSUInteger i) { mine[i].options(); });
			}
		})];
	}
	self.sections = @[mine, found, more];
	[self.tableView reloadData];
}

- (void)open:(NSString *)host with:(NSDictionary *)s
{
	if ([self saved][host]) {
		[self connect:host user:s[@"user"] ?: @"" password:secret_get(host) ?: @"" share:s[@"share"] form:nil was:nil];
	} else {
		[self ask:host with:s note:nil];
	}
}

- (void)forget:(NSString *)host
{
	secret_set(host, nil);
	[self save:host as:nil];
	/* (the one the app was built for would be back in the list) */
	[NSUserDefaults.standardUserDefaults setObject:host forKey:@"forgotten"];
}

- (void)keep:(NSString *)host user:(NSString *)user password:(NSString *)password share:(NSString *)share
{
	secret_set(host, user.length ? password : nil);
	[self save:host as:@{@"user": user, @"share": share ?: @""}];
}

/* A server's address and sign-in, to fill in or to change. host: nil for a new one. */
- (void)ask:(NSString *)host with:(NSDictionary *)s note:(NSString *)note
{
	NSString *share = [s[@"share"] length] ? [@"/" stringByAppendingString:s[@"share"]] : @"";
	FormController *f = [[FormController alloc] initWithTitle:host ?: @"Add a server" fields:@[
		[FormField key:@"address" title:@"Address" value:host ? [NSString stringWithFormat:@"smb://%@%@", host, share] : nil
		    placeholder:@"smb://name or 192.168.1.20, and /share if you like" secure:NO],
		[FormField key:@"user" title:@"User name" value:s[@"user"] placeholder:@"guest" secure:NO],
		[FormField key:@"password" title:@"Password" value:host ? secret_get(host) : nil placeholder:@"none" secure:YES]]];
	f.note = note;
	__weak ServersController *me = self;
	/* the form's values; nil, and it says so, without an address */
	NSDictionary *(^read)(FormController *, NSDictionary *) = ^NSDictionary *(FormController *form, NSDictionary *v) {
		NSDictionary *d = parse_smb(v[@"address"]);
		if (!d) {
			[form say:@"Which server? A name or an address, like smb://nas or 192.168.1.20" busy:NO];
			return nil;
		}
		return @{@"host": d[@"host"], @"share": d[@"share"] ?: @"", @"user": [v[@"user"] length] ? v[@"user"] : d[@"user"] ?: @"",
		    @"password": v[@"password"]};
	};
	[f addButton:@"Connect" action:^(FormController *form, NSDictionary *v) {
		NSDictionary *d = read(form, v);
		if (d) {
			[me connect:d[@"host"] user:d[@"user"] password:d[@"password"] share:d[@"share"] form:form was:host];
		}
	}];
	[f addButton:@"Save without connecting" action:^(FormController *form, NSDictionary *v) {
		NSDictionary *d = read(form, v);
		if (d && !me.connecting) {
			if (host && ![host isEqual:d[@"host"]]) {
				[me forget:host];
			}
			[me keep:d[@"host"] user:d[@"user"] password:d[@"password"] share:d[@"share"]];
			[form.navigationController popToRootViewControllerAnimated:NO];
		}
	}];
	if (host && ([self saved][host] || ![self.announced containsObject:host])) {
		[f addButton:@"Forget this server" action:^(FormController *form, NSDictionary *v) {
			(void)v;
			[me forget:host];
			[form.navigationController popToRootViewControllerAnimated:NO];
		}];
	}
	[self.navigationController pushViewController:f animated:NO];
}

/* form: where it was asked for, or nil when it was saved; was: the server's name before it was changed there, or nil */
- (void)connect:(NSString *)host user:(NSString *)user password:(NSString *)password share:(NSString *)share form:(FormController *)form
    was:(NSString *)was
{
	if (self.connecting) {
		return;
	}
	self.connecting = YES;
	[form say:@"Connecting\u2026" busy:YES];
	self.title = form ? @"Files" : [NSString stringWithFormat:@"Files: %@\u2026", host];
	UINavigationController *nav = self.navigationController;
	UIViewController *top = nav.topViewController;
	behind(^{
		SMBLogin *l = [SMBLogin new];
		l.address = find_smb(host);
		l.user = user;
		l.password = password;
		NSError *e = nil;
		NSArray *shares = nil;
		SMBShare *one = nil;
		if (!l.address) {
			e = [NSError errorWithDomain:SMBErrorDomain code:EHOSTUNREACH userInfo:@{NSLocalizedDescriptionKey:
			    [NSString stringWithFormat:@"There is no server called %@ on this network. Its address (like 192.168.1.20) may work.", host]}];
		} else if (share.length) {
			one = [[SMBShare alloc] initWithLogin:l share:share];
			if (![one list:@"" error:&e]) {
				one = nil;
			}
		} else {
			shares = [SMBShare sharesFor:l error:&e];
		}
		front(^{
			self.connecting = NO;
			self.title = @"Files";
			NSLog(@"FilesTV: %@: %@", l.address ? @"asked the server" : @"no address", e ? e.localizedDescription : @"ok");
			if (nav.topViewController != top) {
				return;                 /* Menu, meanwhile */
			}
			if (!shares && !one) {
				if (form) {
					[form say:e.localizedDescription busy:NO];
				} else if (e.code == EACCES) {
					[self ask:host with:@{@"user": user, @"share": share ?: @""} note:e.localizedDescription];
				} else {
					say(self, host, e.localizedDescription);
				}
				return;
			}
			if (was && ![was isEqual:host]) {
				[self forget:was];
			}
			[self keep:host user:user password:password share:share];
			UIViewController *next = one ? [[FolderController alloc] initWithLogin:l share:one path:@""] :
			    [[SharesController alloc] initWithLogin:l title:host shares:shares];
			[nav setViewControllers:@[nav.viewControllers[0], next] animated:NO];
		});
	});
}

@end

@interface FilesSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic) UIWindow *window;
@end

@implementation FilesSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	(void)session; (void)options;
	self.window = app_window(scene, [ServersController new]);
}

@end

@interface FilesAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation FilesAppDelegate
@end

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([FilesAppDelegate class]));
	}
}
