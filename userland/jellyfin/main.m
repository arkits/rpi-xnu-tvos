/*
 * JellyTV: a client for Jellyfin (jellyfin.org): films, series and music of a server at home.
 *
 * H.264 plays on this port, by the processor, and HEVC, by the Pi 4's decoder; the server converts everything else, and
 * pictures larger than the quality chosen in Settings. The sign-in's token is kept in the keychain if there is one (common/kit.m);
 * the password isn't kept.
 */
#import <UIKit/UIKit.h>
#import <ImageIO/ImageIO.h>
#import "api.h"
#import "../common/kit.h"
#import "../common/player.h"
#import "../common/rows.h"

static Jellyfin *jelly;
static NSString *const item_fields = @"Overview,PrimaryImageAspectRatio,ChildCount";

static NSUserDefaults *prefs(void) { return NSUserDefaults.standardUserDefaults; }
static int quality(void) { return (int)[prefs() integerForKey:@"height"] ?: 480; }

/* The servers: address -> {name, id, user (its id), login (the user's name)}. A token is kept apart, by its server. */
static NSDictionary<NSString *, NSDictionary *> *servers(void) { return [prefs() dictionaryForKey:@"servers"] ?: @{}; }
static NSString *token_of(NSString *server) { return [@"token " stringByAppendingString:server]; }

static void
save_server(NSString *server, NSDictionary *what)               /* nil: forget it */
{
	NSMutableDictionary *d = [servers() mutableCopy];
	d[server] = what;
	[prefs() setObject:d forKey:@"servers"];
	if (!what) {
		secret_set(token_of(server), nil);
	}
}

static double
ticks(id t)
{
	return [t isKindOfClass:[NSNumber class]] ? [t doubleValue] / 1e7 : 0;
}

/* JSON's null as nil */
static id
value(NSDictionary *d, NSString *key)
{
	id v = d[key];
	return v == NSNull.null ? nil : v;
}

/* Pictures: fetched and decoded away from the main thread, kept while there is room */

static void
picture(NSURL *url, void (^then)(UIImage *image))
{
	static NSCache<NSURL *, UIImage *> *cache;
	static NSURLSession *session;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		cache = [NSCache new];
		cache.totalCostLimit = 96 << 20;
		NSURLSessionConfiguration *c = NSURLSessionConfiguration.defaultSessionConfiguration;
		c.HTTPMaximumConnectionsPerHost = 3;
		session = [NSURLSession sessionWithConfiguration:c];
	});
	UIImage *there = [cache objectForKey:url];
	if (there) {
		then(there);
		return;
	}
	[[session dataTaskWithURL:url completionHandler:^(NSData *data, NSURLResponse *r, NSError *e) {
		(void)e;
		UIImage *image = nil;
		CGImageSourceRef s = data && ((NSHTTPURLResponse *)r).statusCode == 200 ? CGImageSourceCreateWithData((CFDataRef)data, NULL) : NULL;
		if (s) {
			CGImageRef c = CGImageSourceCreateImageAtIndex(s, 0, (CFDictionaryRef)@{(id)kCGImageSourceShouldCacheImmediately: @YES});
			if (c) {
				image = [UIImage imageWithCGImage:c];
				[cache setObject:image forKey:url cost:CGImageGetBytesPerRow(c) * CGImageGetHeight(c)];
				CGImageRelease(c);
			}
			CFRelease(s);
		}
		dispatch_async(dispatch_get_main_queue(), ^{ then(image); });
	}] resume];
}

/* An item's card: a poster (2:3), a square for music or a still (16:9), with its name under it */

typedef NS_ENUM(int, Shape) { ShapePoster, ShapeWide, ShapeSquare };

static CGSize
shape_size(Shape s)
{
	return s == ShapePoster ? CGSizeMake(220, 330) : s == ShapeWide ? CGSizeMake(380, 214) : CGSizeMake(260, 260);
}

static Shape
item_shape(NSDictionary *item)
{
	NSString *t = item[@"Type"];
	if ([@[@"Episode", @"CollectionFolder", @"UserView", @"Folder", @"Video", @"MusicVideo", @"TvChannel"] containsObject:t]) {
		return ShapeWide;
	}
	return [@[@"MusicAlbum", @"MusicArtist", @"Audio", @"Playlist"] containsObject:t] ? ShapeSquare : ShapePoster;
}

static NSURL *
item_image(NSDictionary *i, Shape shape)
{
	CGSize s = shape_size(shape);
	NSString *iid = i[@"Id"], *type = @"Primary", *tag = value(value(i, @"ImageTags"), @"Primary");
	if (!tag && value(i, @"AlbumPrimaryImageTag")) {
		iid = i[@"AlbumId"];
		tag = i[@"AlbumPrimaryImageTag"];
	} else if (!tag && shape == ShapePoster && value(i, @"SeriesPrimaryImageTag")) {
		iid = i[@"SeriesId"];
		tag = i[@"SeriesPrimaryImageTag"];
	} else if (!tag && [value(i, @"BackdropImageTags") count]) {
		type = @"Backdrop";
		tag = [i[@"BackdropImageTags"] firstObject];
	}
	return tag ? [jelly image:iid type:type tag:tag width:(int)s.width height:(int)s.height] : nil;
}

static NSString *
item_under(NSDictionary *i)
{
	NSString *t = i[@"Type"];
	if ([t isEqual:@"Episode"]) {
		return [NSString stringWithFormat:@"%@ S%@ E%@", value(i, @"SeriesName") ?: @"", value(i, @"ParentIndexNumber") ?: @"?",
		    value(i, @"IndexNumber") ?: @"?"];
	}
	if ([t isEqual:@"Audio"] || [t isEqual:@"MusicAlbum"]) {
		return value(i, @"AlbumArtist") ?: @"";
	}
	id year = value(i, @"ProductionYear");
	return year ? [year description] : @"";
}

@interface Card : UICollectionViewCell
@property (nonatomic) UIImageView *image;
@property (nonatomic) UILabel *title, *under, *big;
@property (nonatomic) UIView *seen;
@property (nonatomic) NSURL *url;
@end

@implementation Card

- (instancetype)initWithFrame:(CGRect)frame
{
	if ((self = [super initWithFrame:frame])) {
		self.image = [UIImageView new];
		self.image.contentMode = UIViewContentModeScaleAspectFill;
		self.image.clipsToBounds = YES;
		self.image.layer.cornerRadius = 10;
		self.image.backgroundColor = [UIColor colorWithWhite:1 alpha:0.08];
		self.image.layer.borderColor = UIColor.whiteColor.CGColor;
		self.big = [UILabel new];
		self.big.font = [UIFont systemFontOfSize:30 weight:UIFontWeightSemibold];
		self.big.numberOfLines = 3;
		self.big.textAlignment = NSTextAlignmentCenter;
		self.seen = [UIView new];
		self.seen.backgroundColor = [UIColor colorWithRed:0 green:0.64 blue:0.86 alpha:1];
		self.title = [UILabel new];
		self.title.font = [UIFont systemFontOfSize:25 weight:UIFontWeightMedium];
		self.under = [UILabel new];
		self.under.font = [UIFont systemFontOfSize:21];
		self.under.textColor = UIColor.grayColor;
		for (UIView *v in @[self.image, self.big, self.seen, self.title, self.under]) {
			[self.contentView addSubview:v];
		}
	}
	return self;
}

- (void)layoutSubviews
{
	[super layoutSubviews];
	CGFloat w = self.contentView.bounds.size.width, h = self.contentView.bounds.size.height - 70;
	self.image.frame = CGRectMake(0, 0, w, h);
	self.big.frame = CGRectInset(self.image.frame, 14, 14);
	self.title.frame = CGRectMake(0, h + 10, w, 32);
	self.under.frame = CGRectMake(0, h + 40, w, 28);
}

- (void)show:(NSDictionary *)i shape:(Shape)shape
{
	NSString *name = i[@"Name"];
	NSNumber *index = value(i, @"IndexNumber");
	self.title.text = index && [@[@"Episode", @"Audio"] containsObject:i[@"Type"]] ? [NSString stringWithFormat:@"%@. %@", index, name] : name;
	self.under.text = item_under(i);
	self.big.text = name;
	self.big.hidden = NO;
	self.image.image = nil;
	double part = [value(value(i, @"UserData"), @"PlayedPercentage") doubleValue] / 100;
	BOOL done = [value(value(i, @"UserData"), @"Played") boolValue];
	CGSize s = shape_size(shape);
	self.seen.hidden = !done && part <= 0;
	self.seen.frame = CGRectMake(0, s.height - 6, s.width * (part > 0 ? MIN(1, part) : 1), 6);
	NSURL *url = item_image(i, shape);
	self.url = url;
	if (url) {
		__weak Card *me = self;
		picture(url, ^(UIImage *image) {
			if (image && [me.url isEqual:url]) {
				me.image.image = image;
				me.big.hidden = YES;
			}
		});
	}
}

- (void)didUpdateFocusInContext:(UIFocusUpdateContext *)context withAnimationCoordinator:(UIFocusAnimationCoordinator *)c
{
	[super didUpdateFocusInContext:context withAnimationCoordinator:c];
	BOOL on = self.focused;
	self.image.layer.borderWidth = on ? 5 : 0;
	[c addCoordinatedAnimations:^{ self.transform = on ? CGAffineTransformMakeScale(1.06, 1.06) : CGAffineTransformIdentity; } completion:nil];
}

@end

/* Opening an item */

static void open_item(UIViewController *from, NSDictionary *item, NSArray<NSDictionary *> *among);

static void
play_from(UIViewController *from, NSDictionary *item, double start, NSArray<NSDictionary *> *queue);

static PlayerController *
player_for(NSDictionary *item, NSDictionary *info, double start, NSArray<NSDictionary *> *queue, UIViewController *from);

/* The sound tracks and subtitles the server has. A stream holds one of each: another choice is another stream. */
static void
choose_track(PlayerController *p, NSDictionary *item, NSDictionary *info, NSArray<NSDictionary *> *queue, UIViewController *from)
{
	NSMutableArray<NSString *> *names = [NSMutableArray array];
	NSMutableArray<NSArray<NSNumber *> *> *picks = [NSMutableArray array];
	NSNumber *sound = info[@"sound"], *subtitles = info[@"subtitles"];
	void (^add)(NSString *, NSNumber *, NSNumber *) = ^(NSString *name, NSNumber *a, NSNumber *s) {
		BOOL on = [a isEqual:sound] && [s isEqual:subtitles];
		[names addObject:on ? [@"\u2713 " stringByAppendingString:name] : name];
		[picks addObject:@[a, s]];
	};
	for (NSDictionary *m in info[@"streams"]) {
		if ([m[@"Type"] isEqual:@"Audio"]) {
			add([@"Sound: " stringByAppendingString:value(m, @"DisplayTitle") ?: @"?"], m[@"Index"], subtitles);
		}
	}
	add(@"Subtitles: off", sound, @-1);
	for (NSDictionary *m in info[@"streams"]) {
		if ([m[@"Type"] isEqual:@"Subtitle"]) {
			add([@"Subtitles: " stringByAppendingString:value(m, @"DisplayTitle") ?: @"?"], sound, m[@"Index"]);
		}
	}
	__weak PlayerController *old = p;
	choose(p, @"Sound and subtitles", names, ^(NSUInteger i) {
		if ([picks[i] isEqual:@[sound, subtitles]]) {
			return;
		}
		[jelly play:item height:quality() from:info[@"MediaSourceId"] sound:picks[i][0] subtitles:picks[i][1]
		    then:^(NSDictionary *new, NSError *error) {
			if (error && old) {
				say(old, item[@"Name"], error.localizedDescription);
			} else if (!error) {
				[old close:player_for(item, new, old.position, queue, from)];
			}
		}];
	});
}

/* its player, reporting to the server where it is */
static PlayerController *
player_for(NSDictionary *item, NSDictionary *info, double start, NSArray<NSDictionary *> *queue, UIViewController *from)
{
	NSString *iid = item[@"Id"];
	BOOL audio = [item[@"MediaType"] isEqual:@"Audio"];
	PlayerController *p = [[PlayerController alloc] initWithAsset:[AVURLAsset URLAssetWithURL:info[@"url"] options:nil]
	    title:item[@"Name"] subtitle:item_under(item) start:start];
	Jellyfin *j = jelly;
	p.event = ^(PlayerEvent e, double at, BOOL paused) {
		[j report:e == PlayerStarted ? @"" : e == PlayerProgress ? @"/Progress" : @"/Stopped" item:iid info:info at:at paused:paused];
	};
	if (!audio) {
		__weak UIViewController *under = from;
		p.subtitled = [info[@"subtitles"] intValue] >= 0;
		p.tracks = ^(PlayerController *player) { choose_track(player, item, info, queue, under); };
	}
	if (audio) {
		p.artwork = [[UIImage systemImageNamed:@"music.note" withConfiguration:
		    [UIImageSymbolConfiguration configurationWithPointSize:260]] imageWithTintColor:UIColor.systemPurpleColor
		    renderingMode:UIImageRenderingModeAlwaysOriginal];
		NSUInteger at = [queue indexOfObjectPassingTest:^BOOL(NSDictionary *i, NSUInteger n, BOOL *stop) {
			(void)n; (void)stop;
			return [i[@"Id"] isEqual:iid];
		}];
		__weak UIViewController *below = from;
		p.next = ^PlayerController *{
			/* where to play it from takes a question to the server first */
			if (at != NSNotFound && at + 1 < queue.count) {
				dispatch_async(dispatch_get_main_queue(), ^{ play_from(below, queue[at + 1], 0, queue); });
			}
			return nil;
		};
	}
	return p;
}

static void
play_from(UIViewController *from, NSDictionary *item, double start, NSArray<NSDictionary *> *queue)
{
	if (!from) {
		return;
	}
	[jelly play:item height:quality() from:nil sound:nil subtitles:nil then:^(NSDictionary *info, NSError *error) {
		if (from.presentedViewController || !from.view.window) {
			return;                         /* gone elsewhere meanwhile */
		}
		if (error) {
			say(from, item[@"Name"], error.localizedDescription);
			return;
		}
		[from presentViewController:player_for(item, info, start, queue, from) animated:NO completion:nil];
	}];
}

/* Rows of cards under headings */

@interface Shelf : NSObject
@property (nonatomic, copy) NSString *title;
@property (nonatomic) NSArray<NSDictionary *> *items;
@property (nonatomic) Shape shape;
@end
@implementation Shelf
@end

@interface Heading : UICollectionReusableView
@property (nonatomic) UILabel *label;
@end
@implementation Heading
- (instancetype)initWithFrame:(CGRect)frame
{
	if ((self = [super initWithFrame:frame])) {
		self.label = [[UILabel alloc] initWithFrame:self.bounds];
		self.label.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
		self.label.font = [UIFont systemFontOfSize:32 weight:UIFontWeightSemibold];
		[self addSubview:self.label];
	}
	return self;
}
@end

@interface ShelvesController : UICollectionViewController
@property (nonatomic) NSArray<Shelf *> *shelves;
@property (nonatomic) BOOL sideways;                            /* each shelf in one row that scrolls */
@property (nonatomic) UILabel *empty;
- (instancetype)initSideways:(BOOL)sideways;
- (void)show:(NSArray<Shelf *> *)shelves;
- (void)nearEnd;                                                /* the last cards are about to be seen */
@end

@implementation ShelvesController

- (instancetype)initSideways:(BOOL)sideways
{
	__block __weak ShelvesController *me;
	UICollectionViewCompositionalLayout *l = [[UICollectionViewCompositionalLayout alloc] initWithSectionProvider:
	    ^NSCollectionLayoutSection *(NSInteger n, id<NSCollectionLayoutEnvironment> env) {
		(void)env;
		CGSize s = shape_size(me.shelves[(NSUInteger)n].shape);
		NSCollectionLayoutSize *one = [NSCollectionLayoutSize sizeWithWidthDimension:[NSCollectionLayoutDimension absoluteDimension:s.width]
		    heightDimension:[NSCollectionLayoutDimension absoluteDimension:s.height + 70]];
		NSCollectionLayoutItem *item = [NSCollectionLayoutItem itemWithLayoutSize:one];
		NSCollectionLayoutSize *all = sideways ? one : [NSCollectionLayoutSize sizeWithWidthDimension:
		    [NSCollectionLayoutDimension fractionalWidthDimension:1] heightDimension:[NSCollectionLayoutDimension absoluteDimension:s.height + 70]];
		NSCollectionLayoutGroup *g = [NSCollectionLayoutGroup horizontalGroupWithLayoutSize:all subitems:@[item]];
		g.interItemSpacing = [NSCollectionLayoutSpacing fixedSpacing:36];
		NSCollectionLayoutSection *sec = [NSCollectionLayoutSection sectionWithGroup:g];
		sec.interGroupSpacing = 36;
		sec.contentInsets = NSDirectionalEdgeInsetsMake(16, 90, 36, 90);
		if (sideways) {
			sec.orthogonalScrollingBehavior = UICollectionLayoutSectionOrthogonalScrollingBehaviorContinuous;
		}
		if (me.shelves[(NSUInteger)n].title) {
			sec.boundarySupplementaryItems = @[[NSCollectionLayoutBoundarySupplementaryItem boundarySupplementaryItemWithLayoutSize:
			    [NSCollectionLayoutSize sizeWithWidthDimension:[NSCollectionLayoutDimension fractionalWidthDimension:1]
			    heightDimension:[NSCollectionLayoutDimension absoluteDimension:44]] elementKind:UICollectionElementKindSectionHeader
			    alignment:NSRectAlignmentTop]];
		}
		return sec;
	}];
	if ((self = [super initWithCollectionViewLayout:l])) {
		me = self;
		self.sideways = sideways;
		self.shelves = @[];
	}
	return self;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.collectionView.backgroundColor = UIColor.clearColor;
	self.collectionView.remembersLastFocusedIndexPath = YES;
	[self.collectionView registerClass:[Card class] forCellWithReuseIdentifier:@"card"];
	[self.collectionView registerClass:[Heading class] forSupplementaryViewOfKind:UICollectionElementKindSectionHeader withReuseIdentifier:@"h"];
	self.empty = [UILabel new];
	self.empty.textAlignment = NSTextAlignmentCenter;
	self.empty.numberOfLines = 0;
	self.empty.font = [UIFont systemFontOfSize:34];
	self.empty.textColor = UIColor.lightGrayColor;
	self.empty.text = @"\u2026";
	self.collectionView.backgroundView = self.empty;
}

- (void)show:(NSArray<Shelf *> *)shelves
{
	self.shelves = shelves;
	[self.collectionView reloadData];
	NSUInteger n = 0;
	for (Shelf *s in shelves) {
		n += s.items.count;
	}
	self.empty.text = n ? nil : @"There is nothing here.";
}

- (void)nearEnd {}

- (NSInteger)numberOfSectionsInCollectionView:(UICollectionView *)v { (void)v; return (NSInteger)self.shelves.count; }
- (NSInteger)collectionView:(UICollectionView *)v numberOfItemsInSection:(NSInteger)s { (void)v; return (NSInteger)self.shelves[(NSUInteger)s].items.count; }

- (UICollectionViewCell *)collectionView:(UICollectionView *)v cellForItemAtIndexPath:(NSIndexPath *)p
{
	Card *c = [v dequeueReusableCellWithReuseIdentifier:@"card" forIndexPath:p];
	Shelf *s = self.shelves[(NSUInteger)p.section];
	[c show:s.items[(NSUInteger)p.item] shape:s.shape];
	if (p.section == (NSInteger)self.shelves.count - 1 && p.item + 12 >= (NSInteger)s.items.count) {
		dispatch_async(dispatch_get_main_queue(), ^{ [self nearEnd]; });
	}
	return c;
}

- (UICollectionReusableView *)collectionView:(UICollectionView *)v viewForSupplementaryElementOfKind:(NSString *)kind atIndexPath:(NSIndexPath *)p
{
	Heading *h = [v dequeueReusableSupplementaryViewOfKind:kind withReuseIdentifier:@"h" forIndexPath:p];
	h.label.text = self.shelves[(NSUInteger)p.section].title;
	return h;
}

- (void)collectionView:(UICollectionView *)v didSelectItemAtIndexPath:(NSIndexPath *)p
{
	(void)v;
	NSArray *items = self.shelves[(NSUInteger)p.section].items;
	open_item(self, items[(NSUInteger)p.item], items);
}

@end

/* All of a library, a folder, a series, a season, an album; or what a search found */

@interface GridController : ShelvesController
@property (nonatomic, copy) NSString *path;
@property (nonatomic, copy) NSDictionary *query;
@property (nonatomic) NSMutableArray *items;
@property (nonatomic) NSInteger total;
@property (nonatomic) BOOL asking;
@end

@implementation GridController

- (instancetype)initWithTitle:(NSString *)title path:(NSString *)path query:(NSDictionary *)query
{
	if ((self = [super initSideways:NO])) {
		self.title = title;
		self.path = path;
		self.query = query;
		self.items = [NSMutableArray array];
		self.total = -1;
	}
	return self;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	[self nearEnd];
}

- (void)nearEnd
{
	if (self.asking || (self.total >= 0 && (NSInteger)self.items.count >= self.total)) {
		return;
	}
	self.asking = YES;
	NSMutableDictionary *q = [@{@"userId": jelly.user, @"fields": item_fields, @"limit": @"60",
	    @"startIndex": @(self.items.count).stringValue} mutableCopy];
	[q addEntriesFromDictionary:self.query];
	__weak GridController *weak = self;
	[jelly get:self.path query:q then:^(id json, NSError *error) {
		GridController *me = weak;
		me.asking = NO;
		if (error) {
			me.total = (NSInteger)me.items.count;
			if (!me.items.count) {
				me.empty.text = error.localizedDescription;
			}
			return;
		}
		NSArray *more = json[@"Items"];
		NSUInteger had = me.items.count;
		[me.items addObjectsFromArray:more];
		me.total = more.count ? [json[@"TotalRecordCount"] integerValue] : (NSInteger)me.items.count;
		if (had) {
			/* added at the end, so that the focus stays where it is */
			Shelf *s = me.shelves[0];
			NSMutableArray *paths = [NSMutableArray array];
			for (NSUInteger i = had; i < me.items.count; i++) {
				[paths addObject:[NSIndexPath indexPathForItem:(NSInteger)i inSection:0]];
			}
			[me.collectionView performBatchUpdates:^{
				s.items = [me.items copy];
				[me.collectionView insertItemsAtIndexPaths:paths];
			} completion:nil];
			return;
		}
		Shelf *s = [Shelf new];
		s.items = [me.items copy];
		s.shape = more.count ? item_shape(more[0]) : ShapePoster;
		[me show:@[s]];
	}];
}

@end

/* A film or an episode */

@interface DetailController : UIViewController
@property (nonatomic) NSDictionary *item;
@property (nonatomic) UIStackView *buttons;
@property (nonatomic) UILabel *facts, *story;
@end

@implementation DetailController

- (instancetype)initWithItem:(NSDictionary *)item
{
	if ((self = [super init])) {
		self.item = item;
	}
	return self;
}

- (UILabel *)label:(CGRect)frame size:(CGFloat)size weight:(UIFontWeight)weight
{
	UILabel *l = [[UILabel alloc] initWithFrame:frame];
	l.font = [UIFont systemFontOfSize:size weight:weight];
	l.textColor = UIColor.whiteColor;
	l.numberOfLines = 0;
	[self.view addSubview:l];
	return l;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	UIImageView *back = [[UIImageView alloc] initWithFrame:self.view.bounds];
	back.contentMode = UIViewContentModeScaleAspectFill;
	back.alpha = 0.3;
	[self.view addSubview:back];
	NSString *tag = [value(self.item, @"BackdropImageTags") firstObject], *of = self.item[@"Id"];
	if (!tag && (tag = [value(self.item, @"ParentBackdropImageTags") firstObject])) {
		of = self.item[@"ParentBackdropItemId"];
	}
	if (tag) {
		picture([jelly image:of type:@"Backdrop" tag:tag width:1280 height:720], ^(UIImage *i) { back.image = i; });
	}
	Shape shape = item_shape(self.item);
	CGSize s = shape_size(shape);
	CGFloat k = shape == ShapePoster ? 1.9 : 1.4;
	UIImageView *poster = [[UIImageView alloc] initWithFrame:CGRectMake(1830 - s.width * k, 200, s.width * k, s.height * k)];
	poster.contentMode = UIViewContentModeScaleAspectFill;
	poster.clipsToBounds = YES;
	poster.layer.cornerRadius = 14;
	[self.view addSubview:poster];
	NSURL *u = item_image(self.item, shape);
	if (u) {
		picture(u, ^(UIImage *i) { poster.image = i; });
	}
	UILabel *title = [self label:CGRectMake(90, 190, 1080, 140) size:58 weight:UIFontWeightBold];
	title.numberOfLines = 2;
	title.adjustsFontSizeToFitWidth = YES;
	title.text = self.item[@"Name"];
	self.facts = [self label:CGRectMake(90, 340, 1080, 44) size:30 weight:UIFontWeightMedium];
	self.facts.textColor = UIColor.lightGrayColor;
	self.story = [self label:CGRectMake(90, 540, 1080, 420) size:31 weight:UIFontWeightRegular];
	self.buttons = [[UIStackView alloc] initWithFrame:CGRectMake(90, 420, 1080, 80)];
	self.buttons.spacing = 30;
	[self.buttons addArrangedSubview:[UIView new]];         /* takes the rest of the row */
	[self.view addSubview:self.buttons];
}

- (void)viewWillDisappear:(BOOL)animated
{
	[super viewWillDisappear:animated];
	[self.navigationController setNavigationBarHidden:NO animated:NO];
}

/* again after playing: where it was left has changed */
- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	[self.navigationController setNavigationBarHidden:YES animated:NO];     /* the picture has the whole screen */
	[self fill];
	/* (a moment later, when the server has the player's last report) */
	__weak DetailController *me = self;
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
		[jelly get:[@"/Items/" stringByAppendingString:me.item[@"Id"] ?: @""] query:@{@"userId": jelly.user ?: @""} then:^(id json, NSError *error) {
			if (!error && [json isKindOfClass:[NSDictionary class]]) {
				me.item = json;
				[me fill];
			}
		}];
	});
}

- (void)button:(NSString *)title do:(void (^)(void))what
{
	[self.buttons insertArrangedSubview:plain_button(title, what) atIndex:self.buttons.arrangedSubviews.count - 1];
}

- (void)fill
{
	NSDictionary *i = self.item, *mine = value(i, @"UserData");
	NSMutableArray *facts = [NSMutableArray array];
	NSString *under = item_under(i);
	int minutes = (int)(ticks(value(i, @"RunTimeTicks")) / 60 + 0.5);
	if (under.length) {
		[facts addObject:under];
	}
	if (minutes) {
		[facts addObject:[NSString stringWithFormat:@"%d min", minutes]];
	}
	if (value(i, @"OfficialRating")) {
		[facts addObject:i[@"OfficialRating"]];
	}
	for (NSDictionary *s in value(i, @"MediaStreams")) {
		if ([s[@"Type"] isEqual:@"Video"]) {
			[facts addObject:[NSString stringWithFormat:@"%@p %@", value(s, @"Height") ?: @"?", [value(s, @"Codec") uppercaseString] ?: @""]];
			break;
		}
	}
	self.facts.text = [facts componentsJoinedByString:@"   "];
	self.story.text = value(i, @"Overview");
	CGFloat h = MIN(420, [self.story sizeThatFits:CGSizeMake(1080, 0)].height);
	self.story.frame = CGRectMake(90, 540, 1080, h);

	double at = ticks(value(mine, @"PlaybackPositionTicks"));
	BOOL seen = [value(mine, @"Played") boolValue];
	NSString *state = [NSString stringWithFormat:@"%.0f %d", at, seen];
	if ([self.buttons.accessibilityLabel isEqual:state]) {
		return;                                 /* the same buttons: leave the focus alone */
	}
	self.buttons.accessibilityLabel = state;
	for (UIView *v in [self.buttons.arrangedSubviews subarrayWithRange:NSMakeRange(0, self.buttons.arrangedSubviews.count - 1)]) {
		[v removeFromSuperview];
	}
	__weak DetailController *me = self;
	if (at > 0) {
		[self button:[NSString stringWithFormat:@"Resume at %d:%02d", (int)at / 60, (int)at % 60] do:^{ play_from(me, me.item, at, nil); }];
	}
	[self button:at > 0 ? @"From the start" : @"Play" do:^{ play_from(me, me.item, 0, nil); }];
	[self button:seen ? @"Not seen" : @"Seen" do:^{
		NSString *path = [NSString stringWithFormat:@"/UserPlayedItems/%@", me.item[@"Id"]];
		JellyAnswer then = ^(id json, NSError *error) { (void)json; if (!error) [me viewWillAppear:NO]; };
		[jelly send:seen ? @"DELETE" : @"POST" path:path query:@{@"userId": jelly.user} body:nil then:then];
	}];
	[self setNeedsFocusUpdate];
}

@end

static void
open_item(UIViewController *from, NSDictionary *item, NSArray<NSDictionary *> *among)
{
	NSString *type = item[@"Type"], *iid = item[@"Id"], *name = item[@"Name"], *kind = value(item, @"CollectionType");
	UIViewController *v;
	if ([type isEqual:@"Audio"]) {
		play_from(from, item, 0, among);
		return;
	}
	if ([type isEqual:@"Series"]) {
		v = [[GridController alloc] initWithTitle:name path:[NSString stringWithFormat:@"/Shows/%@/Seasons", iid] query:nil];
	} else if ([type isEqual:@"Season"]) {
		v = [[GridController alloc] initWithTitle:[NSString stringWithFormat:@"%@: %@", value(item, @"SeriesName") ?: @"", name]
		    path:[NSString stringWithFormat:@"/Shows/%@/Episodes", item[@"SeriesId"]] query:@{@"seasonId": iid}];
	} else if ([type isEqual:@"MusicArtist"]) {
		v = [[GridController alloc] initWithTitle:name path:@"/Items" query:@{@"albumArtistIds": iid, @"recursive": @"true",
		    @"includeItemTypes": @"MusicAlbum", @"sortBy": @"ProductionYear,SortName"}];
	} else if ([type isEqual:@"MusicAlbum"]) {
		v = [[GridController alloc] initWithTitle:name path:@"/Items" query:@{@"parentId": iid, @"sortBy": @"ParentIndexNumber,IndexNumber,SortName"}];
	} else if ([kind isEqual:@"movies"] || [kind isEqual:@"tvshows"] || [kind isEqual:@"music"]) {
		v = [[GridController alloc] initWithTitle:name path:@"/Items" query:@{@"parentId": iid, @"recursive": @"true", @"sortBy": @"SortName",
		    @"includeItemTypes": [kind isEqual:@"movies"] ? @"Movie" : [kind isEqual:@"music"] ? @"MusicAlbum" : @"Series"}];
	} else if ([value(item, @"IsFolder") boolValue]) {
		v = [[GridController alloc] initWithTitle:name path:@"/Items" query:@{@"parentId": iid, @"sortBy": @"IsFolder,SortName"}];
	} else if ([value(item, @"MediaType") isEqual:@"Video"]) {
		v = [[DetailController alloc] initWithItem:item];
	} else {
		say(from, name, @"There is nothing here to show this kind of item.");
		return;
	}
	[from.navigationController pushViewController:v animated:NO];
}

/* The first screen when signed in */

static void first_screens(UINavigationController *nav);
static NSDictionary *current(void);
static UIViewController *servers_screen(void);

@interface HomeController : ShelvesController
@property (nonatomic) NSUInteger round;
@end

/* a plain bar button item is white on white here until it has the focus */
static UIBarButtonItem *
bar_button(NSString *title, void (^act)(void))
{
	return [[UIBarButtonItem alloc] initWithCustomView:plain_button(title, act)];
}

@implementation HomeController

- (instancetype)init
{
	if ((self = [super initSideways:YES])) {
		self.title = current()[@"name"] ?: @"Jellyfin";
	}
	return self;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	__weak HomeController *me = self;
	self.navigationItem.leftBarButtonItem = bar_button(@"Search", ^{ [me search]; });
	self.navigationItem.rightBarButtonItem = bar_button(@"Settings", ^{ [me settings]; });
}

- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	[self load];
}

- (void)search
{
	[KeyboardController askFrom:self title:@"Search" text:@"" secure:NO done:^(NSString *text) {
		if (text.length) {
			[self.navigationController pushViewController:[[GridController alloc] initWithTitle:[NSString stringWithFormat:@"\u201c%@\u201d", text]
			    path:@"/Items" query:@{@"searchTerm": text, @"recursive": @"true",
			    @"includeItemTypes": @"Movie,Series,Episode,MusicAlbum,Audio,Video"}] animated:NO];
		}
	}];
}

- (void)settings
{
	static const int heights[] = {360, 480, 720, 1080};
	NSMutableArray *names = [NSMutableArray array];
	for (int i = 0; i < 4; i++) {
		[names addObject:[NSString stringWithFormat:@"%@Video up to %dp", heights[i] == quality() ? @"\u2713 " : @"", heights[i]]];
	}
	[names addObjectsFromArray:@[@"Servers\u2026", @"Sign out"]];
	choose(self, @"Settings", names, ^(NSUInteger i) {
		if (i < 4) {
			[prefs() setInteger:heights[i] forKey:@"height"];
			return;
		}
		if (i == 4) {
			[self.navigationController pushViewController:servers_screen() animated:NO];
			return;
		}
		[jelly post:@"/Sessions/Logout" query:nil body:nil then:^(id json, NSError *error) { (void)json; (void)error; }];
		[self signedOut];
	});
}

- (void)signedOut
{
	secret_set(token_of(jelly.server), nil);
	jelly = nil;
	first_screens(self.navigationController);
}

/* All shelves are asked for at once and shown together, in their order, when the last has come. */
- (void)load
{
	NSUInteger round = ++self.round;
	NSString *user = jelly.user;
	__weak HomeController *weak = self;
	[jelly get:@"/UserViews" query:@{@"userId": user} then:^(id json, NSError *error) {
		HomeController *me = weak;
		if (!me || round != me.round) {
			return;
		}
		if (error.code == 401) {
			[me signedOut];
			return;
		}
		if (error) {
			if (!me.shelves.count) {
				me.empty.text = [NSString stringWithFormat:@"%@\n%@\n\nIts address can be changed in Settings, Servers.",
				    jelly.server, error.localizedDescription];
				dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
					if (weak.view.window && round == weak.round) {
						[weak load];
					}
				});
			}
			return;
		}
		NSArray *views = json[@"Items"];
		NSMutableArray *asks = [NSMutableArray arrayWithObjects:
		    @[@"Continue watching", @"/UserItems/Resume", @{@"userId": user, @"limit": @"12", @"mediaTypes": @"Video", @"fields": item_fields}],
		    @[@"Next up", @"/Shows/NextUp", @{@"userId": user, @"limit": @"12", @"fields": item_fields}], nil];
		for (NSDictionary *v in views) {
			NSString *kind = value(v, @"CollectionType");
			if (![kind isEqual:@"playlists"] && ![kind isEqual:@"livetv"] && ![kind isEqual:@"boxsets"]) {
				[asks addObject:@[[@"Latest in " stringByAppendingString:v[@"Name"]], @"/Items/Latest",
				    @{@"userId": user, @"parentId": v[@"Id"], @"limit": @"16", @"fields": item_fields}]];
			}
		}
		NSMutableArray *shelves = [NSMutableArray array];
		for (NSUInteger i = 0; i < asks.count; i++) {
			[shelves addObject:[Shelf new]];
		}
		dispatch_group_t all = dispatch_group_create();
		[asks enumerateObjectsUsingBlock:^(NSArray *ask, NSUInteger i, BOOL *stop) {
			(void)stop;
			dispatch_group_enter(all);
			[jelly get:ask[1] query:ask[2] then:^(id j, NSError *e) {
				Shelf *s = shelves[i];
				s.title = ask[0];
				s.items = e ? @[] : [j isKindOfClass:[NSArray class]] ? j : j[@"Items"] ?: @[];
				s.shape = i < 2 ? ShapeWide : s.items.count ? item_shape(s.items[0]) : ShapePoster;
				dispatch_group_leave(all);
			}];
		}];
		dispatch_group_notify(all, dispatch_get_main_queue(), ^{
			if (round != weak.round) {
				return;
			}
			Shelf *libraries = [Shelf new];
			libraries.title = @"Libraries";
			libraries.items = views;
			libraries.shape = ShapeWide;
			[shelves insertObject:libraries atIndex:2];
			[shelves filterUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(Shelf *s, NSDictionary *b) { (void)b; return s.items.count > 0; }]];
			/* nothing new: leave the focus alone */
			BOOL same = shelves.count == weak.shelves.count;
			for (NSUInteger i = 0; same && i < shelves.count; i++) {
				same = [((Shelf *)shelves[i]).items isEqual:weak.shelves[i].items];
			}
			if (!same || !shelves.count) {
				[weak show:shelves];
			}
		});
	}];
}

@end

/* Signing in */

@interface CodeController : UIViewController
@property (nonatomic, copy) void (^stop)(void);
@property (nonatomic) UILabel *code;
@end

@implementation CodeController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.title = @"Quick Connect";
	self.code = [[UILabel alloc] initWithFrame:CGRectMake(160, 260, 1600, 560)];
	self.code.numberOfLines = 0;
	self.code.textAlignment = NSTextAlignmentCenter;
	self.code.font = [UIFont systemFontOfSize:40];
	self.code.text = @"\u2026";
	[self.view addSubview:self.code];
}

- (void)viewDidDisappear:(BOOL)animated
{
	[super viewDidDisappear:animated];
	if (self.stop) {
		self.stop();
	}
}

@end

/* info: what the server says of itself, {ServerName, Id}; was: its address before it was changed, or nil */
static void
signed_in(UINavigationController *nav, Jellyfin *j, NSDictionary *info, NSString *login, NSString *was)
{
	jelly = j;
	if (was && ![was isEqual:j.server]) {
		save_server(was, nil);
	}
	secret_set(token_of(j.server), j.token);
	save_server(j.server, @{@"name": value(info, @"ServerName") ?: @"Jellyfin", @"id": value(info, @"Id") ?: @"", @"user": j.user,
	    @"login": login ?: @""});
	[prefs() setObject:j.server forKey:@"server"];
	NSLog(@"JellyTV: signed in to %@ as %@", j.server, login);
	first_screens(nav);
}

static NSString *
device_id(void)
{
	NSString *d = [prefs() stringForKey:@"device"];
	if (!d) {
		d = NSUUID.UUID.UUIDString;
		[prefs() setObject:d forKey:@"device"];
	}
	return d;
}

/* the server named, or why not; then the rest of the sign-in */
static void
reach(FormController *form, NSString *text, void (^then)(Jellyfin *j, NSDictionary *info))
{
	NSString *server = [Jellyfin serverFrom:text];
	if (!server) {
		[form say:@"Which server? A name or an address, like 192.168.1.20" busy:NO];
		return;
	}
	[form say:[NSString stringWithFormat:@"Asking %@\u2026", server] busy:YES];
	Jellyfin *j = [[Jellyfin alloc] initWithServer:server device:device_id()];
	[j get:@"/System/Info/Public" query:nil then:^(id json, NSError *error) {
		if (error || ![json isKindOfClass:[NSDictionary class]] || !value(json, @"Version")) {
			[form say:[NSString stringWithFormat:@"%@: %@", server, error.localizedDescription ?: @"this isn't Jellyfin."] busy:NO];
			return;
		}
		[form say:nil busy:NO];
		then(j, json);
	}];
}

/* was: a server that is known already, to sign in to or to change; or nil */
static UIViewController *
sign_in_screen(NSString *address, NSString *was)
{
	NSString *known = address ?: was ?: (servers().count ? nil : [NSBundle.mainBundle objectForInfoDictionaryKey:@"DefaultServer"]);
	FormField *server = [FormField key:@"server" title:@"Address" value:known placeholder:@"http://name:8096, or a name or address" secure:NO];
	FormController *f = [[FormController alloc] initWithTitle:was ? servers()[was][@"name"] ?: @"Jellyfin" : @"Jellyfin" fields:@[server,
		[FormField key:@"user" title:@"User name" value:was ? servers()[was][@"login"] : @"" placeholder:@"" secure:NO],
		[FormField key:@"password" title:@"Password" value:@"" placeholder:@"none" secure:YES]]];
	[f addButton:@"Sign in" action:^(FormController *form, NSDictionary *v) {
		reach(form, v[@"server"], ^(Jellyfin *j, NSDictionary *info) {
			[form say:@"Signing in\u2026" busy:YES];
			[j signInAs:v[@"user"] password:v[@"password"] then:^(NSString *name, NSError *error) {
				[form say:error.localizedDescription busy:NO];
				if (!error && form.navigationController.topViewController == form) {
					signed_in(form.navigationController, j, info, name, was);
				}
			}];
		});
	}];
	[f addButton:@"Quick Connect: sign in with a code, on a phone or computer" action:^(FormController *form, NSDictionary *v) {
		reach(form, v[@"server"], ^(Jellyfin *j, NSDictionary *info) {
			UINavigationController *nav = form.navigationController;
			CodeController *c = [CodeController new];
			[nav pushViewController:c animated:NO];
			__weak CodeController *me = c;
			c.stop = [j quickConnect:^(NSString *code) {
				NSMutableAttributedString *s = [[NSMutableAttributedString alloc] initWithString:
				    @"Where you are signed in to Jellyfin already, open your user menu, then Quick Connect, and enter:\n\n"
				    attributes:@{NSFontAttributeName: [UIFont systemFontOfSize:36]}];
				[s appendAttributedString:[[NSAttributedString alloc] initWithString:code attributes:
				    @{NSFontAttributeName: [UIFont monospacedDigitSystemFontOfSize:120 weight:UIFontWeightBold]}]];
				me.code.attributedText = s;
			} then:^(NSString *name, NSError *error) {
				if (error) {
					me.code.text = error.localizedDescription;
				} else if (nav.topViewController == me) {
					signed_in(nav, j, info, name, was);
				}
			}];
		});
	}];
	if (!known.length) {
		f.note = @"Looking for servers on this network\u2026";
		__weak FormController *me = f;
		dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
			NSArray<NSDictionary *> *found = [Jellyfin serversWithin:3];
			dispatch_async(dispatch_get_main_queue(), ^{
				if (server.value.length) {
					return;
				}
				[me say:found.count ? [NSString stringWithFormat:@"Found: %@", value(found[0], @"Name") ?: @"Jellyfin"] :
				    @"No server answered on this network: type its address." busy:NO];
				if (found.count) {
					server.value = found[0][@"Address"];
					[me.tableView reloadData];
				}
			});
		});
	}
	return f;
}

static BOOL
use_server(NSString *server)
{
	NSString *user = servers()[server][@"user"], *token = server ? secret_get(token_of(server)) : nil;
	if (!user || !token) {
		return NO;
	}
	if (![jelly.server isEqual:server]) {
		jelly = [[Jellyfin alloc] initWithServer:server device:device_id()];
	}
	jelly.token = token;
	jelly.user = user;
	[prefs() setObject:server forKey:@"server"];
	return YES;
}

static NSDictionary *current(void) { return servers()[jelly.server ?: @""]; }

/* The servers: those known, those that answer on this network, and one to type in */
@interface ServersController : RowsController
@property (nonatomic) NSArray<NSDictionary *> *found;
@end

@implementation ServersController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.title = @"Servers";
	self.tint = UIColor.systemPurpleColor;
	self.headers = @[@"", @"On this network"];
	__weak ServersController *me = self;
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		NSArray *found = [Jellyfin serversWithin:3];
		dispatch_async(dispatch_get_main_queue(), ^{
			me.found = found;
			[me fill];
		});
	});
}

- (void)viewWillAppear:(BOOL)animated
{
	[super viewWillAppear:animated];
	[self fill];
}

- (void)fill
{
	__weak ServersController *me = self;
	NSMutableArray<Row *> *known = [NSMutableArray array], *found = [NSMutableArray array];
	NSArray<NSString *> *all = [servers().allKeys sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
	for (NSString *server in all) {
		NSDictionary *d = servers()[server];
		NSString *who = !secret_get(token_of(server)) ? @"signed out" : d[@"login"];
		Row *r = row([server isEqual:jelly.server] ? @"checkmark.circle.fill" : @"server.rack", d[@"name"],
		    [NSString stringWithFormat:@"%@   %@", server, who], ^{
			if (use_server(server)) {
				first_screens(me.navigationController);
			} else {
				[me.navigationController pushViewController:sign_in_screen(server, server) animated:NO];
			}
		});
		r.options = ^{ [me edit:server]; };
		[known addObject:r];
	}
	for (NSDictionary *d in self.found) {
		NSString *server = [Jellyfin serverFrom:[value(d, @"Address") description] ?: @""];
		if (server && !servers()[server]) {
			[found addObject:row(@"network", value(d, @"Name") ?: @"Jellyfin", server, ^{
				[me.navigationController pushViewController:sign_in_screen(server, nil) animated:NO];
			})];
		}
	}
	NSMutableArray<Row *> *more = [NSMutableArray arrayWithObject:row(@"plus", @"Add a server\u2026", nil, ^{
		[me.navigationController pushViewController:sign_in_screen(nil, nil) animated:NO];
	})];
	if (all.count) {
		[more addObject:row(@"pencil", @"Edit a server\u2026", nil, ^{
			if (all.count == 1) {
				[me edit:all[0]];
			} else {
				choose(me, @"Which server?", all, ^(NSUInteger i) { [me edit:all[i]]; });
			}
		})];
	}
	self.sections = @[known, found, more];
	[self.tableView reloadData];
}

/* Another address for the same server keeps its sign-in; a different server never gets this one's token. */
- (void)edit:(NSString *)was
{
	FormController *f = [[FormController alloc] initWithTitle:servers()[was][@"name"] fields:@[
		[FormField key:@"server" title:@"Address" value:was placeholder:@"http://name:8096, or a name or address" secure:NO]]];
	[f addButton:@"Save" action:^(FormController *form, NSDictionary *v) {
		reach(form, v[@"server"], ^(Jellyfin *j, NSDictionary *info) {
			UINavigationController *nav = form.navigationController;
			NSDictionary *d = servers()[was];
			if (nav.topViewController != form) {
				return;
			}
			NSString *token = secret_get(token_of(was));
			if (token && [d[@"id"] length] && [d[@"id"] isEqual:value(info, @"Id")]) {
				j.token = token;
				j.user = d[@"user"];
				signed_in(nav, j, info, d[@"login"], was);
				return;
			}
			[nav popViewControllerAnimated:NO];
			[nav pushViewController:sign_in_screen(j.server, was) animated:NO];
		});
	}];
	[f addButton:@"Forget this server" action:^(FormController *form, NSDictionary *v) {
		(void)v;
		NSString *token = secret_get(token_of(was));
		if (token) {
			Jellyfin *j = [[Jellyfin alloc] initWithServer:was device:device_id()];
			j.token = token;
			[j post:@"/Sessions/Logout" query:nil body:nil then:^(id json, NSError *error) { (void)json; (void)error; (void)j; }];
		}
		save_server(was, nil);
		if ([jelly.server isEqual:was]) {
			jelly = nil;
			first_screens(form.navigationController);
		} else {
			[form.navigationController popViewControllerAnimated:NO];
		}
	}];
	[self.navigationController pushViewController:f animated:NO];
}

@end

static UIViewController *servers_screen(void) { return [ServersController new]; }

/* Home where there is a sign-in, or else the sign-in, with the servers under it */
static void
first_screens(UINavigationController *nav)
{
	NSString *last = [prefs() stringForKey:@"server"];
	if (use_server(last)) {
		[nav setViewControllers:@[[HomeController new]] animated:NO];
		return;
	}
	[nav setViewControllers:servers().count && !servers()[last ?: @""] ? @[servers_screen()] :
	    @[servers_screen(), sign_in_screen(nil, servers()[last ?: @""] ? last : nil)] animated:NO];
}

@interface JellySceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic) UIWindow *window;
@end

@implementation JellySceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	(void)session; (void)options;
	/* (one server's sign-in, as earlier versions kept it) */
	NSString *server = [prefs() stringForKey:@"server"], *user = [prefs() stringForKey:@"user"], *token = secret_get(@"token");
	if (server && user && token && !servers().count) {
		save_server(server, @{@"name": [prefs() stringForKey:@"name"] ?: @"Jellyfin", @"user": user, @"login": @""});
		secret_set(token_of(server), token);
		secret_set(@"token", nil);
	}
	self.window = app_window(scene, [UIViewController new]);
	first_screens((UINavigationController *)self.window.rootViewController);
}

@end

@interface JellyAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation JellyAppDelegate
@end

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([JellyAppDelegate class]));
	}
}
