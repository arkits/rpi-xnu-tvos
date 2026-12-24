#import "smb.h"
#include <errno.h>
#include <fcntl.h>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <smb2/libsmb2-raw.h>
#include <smb2/libsmb2-share-enum.h>

NSString *const SMBErrorDomain = @"SMB";

@implementation SMBItem
@end

@implementation SMBLogin
- (id)copyWithZone:(NSZone *)zone
{
	SMBLogin *l = [[SMBLogin allocWithZone:zone] init];
	l.address = self.address;
	l.user = self.user;
	l.password = self.password;
	return l;
}
@end

/* rc: -errno */
static NSError *
smb_error(struct smb2_context *c, int rc)
{
	int code = rc < 0 ? -rc : EIO;
	/* libsmb2 makes ECONNREFUSED of STATUS_LOGON_FAILURE too: a status from the server means that it did answer */
	if (code == ECONNREFUSED && c && smb2_get_nterror(c)) {
		code = EACCES;
	}
	/* and its -1 with no status is a connection that never came about, not EPERM */
	if (code == EPERM && !(c && smb2_get_nterror(c))) {
		code = ETIMEDOUT;
	}
	NSString *why;
	switch (code) {
	case EACCES: case EPERM: case ECONNREFUSED: case ETIMEDOUT: case EHOSTUNREACH: case ENETUNREACH: case ENOENT:
		why = code == EACCES || code == EPERM ? @"The server refused: wrong name or password, or no permission." :
		    code == ENOENT ? @"It isn't there any more." : @"The server doesn't answer.";
		break;
	default: {
		const char *s = c ? smb2_get_error(c) : NULL;
		why = s && *s ? @(s) : @(strerror(code));
	}
	}
	return [NSError errorWithDomain:SMBErrorDomain code:code userInfo:@{NSLocalizedDescriptionKey: why}];
}

static struct smb2_context *
smb_connect(SMBLogin *login, NSString *share, NSError **error)
{
	struct smb2_context *c = smb2_init_context();
	if (!c) {
		if (error) *error = smb_error(NULL, -ENOMEM);
		return NULL;
	}
	smb2_set_timeout(c, 15);
	smb2_set_security_mode(c, SMB2_NEGOTIATE_SIGNING_ENABLED);
	smb2_set_authentication(c, SMB2_SEC_NTLMSSP);
	NSString *user = login.user.length ? login.user : @"guest", *domain = @"";
	NSRange slash = [user rangeOfString:@"\\"];
	if (slash.location != NSNotFound) {
		domain = [user substringToIndex:slash.location];
		user = [user substringFromIndex:slash.location + 1];
	}
	smb2_set_domain(c, domain.UTF8String);
	smb2_set_user(c, user.UTF8String);
	smb2_set_password(c, login.user.length ? (login.password ?: @"").UTF8String : NULL);
	int rc = smb2_connect_share(c, login.address.UTF8String, share.UTF8String, user.UTF8String);
	if (rc < 0) {
		if (error) *error = smb_error(c, rc);
		smb2_destroy_context(c);
		return NULL;
	}
	return c;
}

@interface SMBShare ()
@property (nonatomic) SMBLogin *login;
@property (nonatomic, copy) NSString *name, *path;
@end

@implementation SMBShare {
	struct smb2_context *ctx;
	struct smb2fh *file;
}

- (instancetype)initWithLogin:(SMBLogin *)login share:(NSString *)name
{
	if ((self = [super init])) {
		self.login = [login copy];
		self.name = name;
	}
	return self;
}

- (void)dealloc
{
	[self drop];
}

/* without a word to the server, which may be gone */
- (void)drop
{
	if (ctx) {
		smb2_destroy_context(ctx);              /* the open file with it */
	}
	ctx = NULL;
	file = NULL;
	self.path = nil;
}

- (void)close
{
	@synchronized (self) {
		if (ctx) {
			if (file) {
				smb2_close(ctx, file);
				file = NULL;
			}
			smb2_disconnect_share(ctx);
		}
		[self drop];
	}
}

/* what: 0 or more when it worked, -errno if not. Tried again on a new connection when the old one had been lost. */
- (int)try:(int (^)(struct smb2_context *c))what error:(NSError **)error
{
	for (int go = 0;; go++) {
		BOOL fresh = !ctx;
		if (fresh && !(ctx = smb_connect(self.login, self.name, error))) {
			return -1;
		}
		int rc = what(ctx);
		if (rc >= 0) {
			return rc;
		}
		/* what a server answers about a file; anything else is the connection's fault */
		BOOL answer = rc == -EACCES || rc == -EPERM || rc == -ENOENT || rc == -ENOTDIR || rc == -EISDIR || rc == -EINVAL;
		if (answer || fresh || go) {
			if (error) *error = smb_error(ctx, rc);
			if (!answer) {
				[self drop];
			}
			return rc;
		}
		NSLog(@"FilesTV: connection lost (%s): connecting again", smb2_get_error(ctx));
		[self drop];
	}
}

+ (NSArray<NSString *> *)sharesFor:(SMBLogin *)login error:(NSError **)error
{
	struct smb2_context *c = smb_connect(login, @"IPC$", error);
	if (!c) {
		return nil;
	}
	NSMutableArray *names = nil;
	struct smb2_share_enum_reply *r = smb2_share_enum_sync(c, SMB2_SHARE_INFO_1);
	if (r) {
		names = [NSMutableArray array];
		for (uint32_t i = 0; i < r->entries_read; i++) {
			struct smb2_share_info_1 *s = &r->share_info.info_1[i];
			NSString *name = s->netname ? @(s->netname) : nil;
			if (name && (s->type & 3) == SMB2_SHARE_TYPE_DISKTREE && !(s->type & SMB2_SHARE_TYPE_HIDDEN) && ![name hasSuffix:@"$"]) {
				[names addObject:name];
			}
		}
		smb2_free_data(c, r);
		[names sortUsingSelector:@selector(localizedStandardCompare:)];
	} else if (error) {
		*error = smb_error(c, -EIO);
	}
	smb2_disconnect_share(c);
	smb2_destroy_context(c);
	return names;
}

- (NSArray<SMBItem *> *)list:(NSString *)path error:(NSError **)error
{
	@synchronized (self) {
		NSMutableArray<SMBItem *> *items = [NSMutableArray array];
		int rc = [self try:^int(struct smb2_context *c) {
			struct smb2dir *d = smb2_opendir(c, path.UTF8String);
			if (!d) {
				/* the call only says that it failed; the server's status says why */
				int e = -nterror_to_errno((uint32_t)smb2_get_nterror(c));
				return e < 0 ? e : -EIO;
			}
			for (struct smb2dirent *e; (e = smb2_readdir(c, d));) {
				NSString *name = @(e->name);
				if (!name || [name hasPrefix:@"."] || [name isEqualToString:@"$RECYCLE.BIN"] ||
				    [name isEqualToString:@"System Volume Information"]) {
					continue;
				}
				SMBItem *i = [SMBItem new];
				i.name = name;
				i.folder = e->st.smb2_type == SMB2_TYPE_DIRECTORY;
				i.size = e->st.smb2_size;
				i.modified = [NSDate dateWithTimeIntervalSince1970:(double)e->st.smb2_mtime];
				[items addObject:i];
			}
			smb2_closedir(c, d);
			return 0;
		} error:error];
		if (rc < 0) {
			return nil;
		}
		[items sortUsingComparator:^NSComparisonResult(SMBItem *a, SMBItem *b) {
			return a.folder != b.folder ? (a.folder ? NSOrderedAscending : NSOrderedDescending) : [a.name localizedStandardCompare:b.name];
		}];
		return items;
	}
}

/* the file open on this connection; 0 or -errno */
- (int)open:(NSString *)path on:(struct smb2_context *)c
{
	if (file && [path isEqualToString:self.path]) {
		return 0;
	}
	if (file) {
		smb2_close(c, file);
		file = NULL;
	}
	file = smb2_open(c, path.UTF8String, O_RDONLY);
	if (!file) {
		int e = -nterror_to_errno((uint32_t)smb2_get_nterror(c));
		return e < 0 ? e : -EIO;
	}
	self.path = path;
	return 0;
}

- (int64_t)sizeOf:(NSString *)path error:(NSError **)error
{
	@synchronized (self) {
		__block struct smb2_stat_64 st;
		int rc = [self try:^int(struct smb2_context *c) {
			int e = [self open:path on:c];
			struct smb2_stat_64 s = {0};
			if (e == 0) {
				e = smb2_fstat(c, self->file, &s);
			}
			st = s;
			return e;
		} error:error];
		return rc < 0 ? -1 : (int64_t)st.smb2_size;
	}
}

- (NSData *)read:(NSString *)path at:(uint64_t)offset length:(size_t)length error:(NSError **)error
{
	@synchronized (self) {
		NSMutableData *data = [NSMutableData dataWithLength:length];
		if (!data) {
			if (error) *error = smb_error(NULL, -ENOMEM);
			return nil;
		}
		__block size_t got = 0;
		int rc = [self try:^int(struct smb2_context *c) {
			int e = [self open:path on:c];
			if (e < 0) {
				return e;
			}
			uint32_t most = MIN(smb2_get_max_read_size(c), 1u << 20);
			while (got < length) {
				int n = smb2_pread(c, self->file, (uint8_t *)data.mutableBytes + got, (uint32_t)MIN(length - got, most), offset + got);
				if (n < 0) {
					return n;
				}
				if (n == 0) {
					break;
				}
				got += (size_t)n;
			}
			return 0;
		} error:error];
		if (rc < 0) {
			return nil;
		}
		data.length = got;
		return data;
	}
}

@end
