#import "player.h"
#import "kit.h"

@interface PlayerLayerView : UIView
@end
@implementation PlayerLayerView
+ (Class)layerClass { return [AVPlayerLayer class]; }
@end

@interface PlayerController ()
@property (nonatomic) AVPlayer *player;
@property (nonatomic) AVPlayerItem *item;
@property (nonatomic, copy) NSString *heading, *under;
@property (nonatomic) double start, target;
@property (nonatomic) BOOL started, stopped, paused, seeking;
@property (nonatomic) UIView *bar, *fill;
@property (nonatomic) UIView *panel;
@property (nonatomic) UILabel *now, *total, *note;
@property (nonatomic) UIActivityIndicatorView *wait;
@property (nonatomic) UIImageView *art;
@property (nonatomic) id ticker;
@property (nonatomic) NSTimer *hide, *jump;
@property (nonatomic) double told, began;
@end

@implementation PlayerController

static NSString *
clock_text(double s)
{
	int t = isfinite(s) && s > 0 ? (int)s : 0;
	return t >= 3600 ? [NSString stringWithFormat:@"%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60]
	    : [NSString stringWithFormat:@"%d:%02d", t / 60, t % 60];
}

- (instancetype)initWithAsset:(AVAsset *)asset title:(NSString *)title subtitle:(NSString *)subtitle start:(double)seconds
{
	if ((self = [super init])) {
		self.item = [AVPlayerItem playerItemWithAsset:asset];
		self.heading = title;
		self.under = subtitle;
		self.start = seconds;
		self.target = -1;
		self.modalPresentationStyle = UIModalPresentationFullScreen;
	}
	return self;
}

- (UILabel *)label:(CGRect)frame size:(CGFloat)size in:(UIView *)v
{
	UILabel *l = [[UILabel alloc] initWithFrame:frame];
	l.font = [UIFont monospacedDigitSystemFontOfSize:size weight:UIFontWeightMedium];
	l.textColor = UIColor.whiteColor;
	[v addSubview:l];
	return l;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = UIColor.blackColor;
	[AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback error:nil];

	self.player = [AVPlayer playerWithPlayerItem:self.item];
	PlayerLayerView *video = [[PlayerLayerView alloc] initWithFrame:self.view.bounds];
	((AVPlayerLayer *)video.layer).player = self.player;
	[self.view addSubview:video];
	if (self.artwork) {
		self.art = [[UIImageView alloc] initWithFrame:CGRectMake(660, 160, 600, 600)];
		self.art.contentMode = UIViewContentModeScaleAspectFit;
		self.art.image = self.artwork;
		[self.view addSubview:self.art];
	}

	self.panel = [[UIView alloc] initWithFrame:CGRectMake(0, 830, 1920, 250)];
	self.panel.backgroundColor = [UIColor colorWithWhite:0 alpha:0.65];
	[self.view addSubview:self.panel];
	[self label:CGRectMake(90, 24, 1740, 54) size:42 in:self.panel].text = self.heading;
	UILabel *under = [self label:CGRectMake(90, 78, 1740, 36) size:27 in:self.panel];
	under.text = self.under;
	under.textColor = UIColor.lightGrayColor;
	self.bar = [[UIView alloc] initWithFrame:CGRectMake(90, 136, 1740, 10)];
	self.bar.backgroundColor = [UIColor colorWithWhite:1 alpha:0.25];
	[self.panel addSubview:self.bar];
	self.fill = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 0, 10)];
	self.fill.backgroundColor = UIColor.whiteColor;
	[self.bar addSubview:self.fill];
	self.now = [self label:CGRectMake(90, 160, 400, 40) size:29 in:self.panel];
	self.total = [self label:CGRectMake(1430, 160, 400, 40) size:29 in:self.panel];
	self.total.textAlignment = NSTextAlignmentRight;
	self.note = [self label:CGRectMake(260, 380, 1400, 320) size:36 in:self.view];
	self.note.numberOfLines = 0;
	self.note.textAlignment = NSTextAlignmentCenter;
	self.wait = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleLarge];
	self.wait.center = CGPointMake(960, 540);
	[self.view addSubview:self.wait];
	[self.wait startAnimating];

	PressView *remote = [[PressView alloc] initWithFrame:self.view.bounds];
	__weak PlayerController *me = self;
	remote.pressed = ^BOOL(UIPressType type) { return [me press:type]; };
	[self.view addSubview:remote];

	[self.item addObserver:self forKeyPath:@"status" options:0 context:NULL];
	[self.player addObserver:self forKeyPath:@"timeControlStatus" options:0 context:NULL];
	[NSNotificationCenter.defaultCenter addObserver:self selector:@selector(ended) name:AVPlayerItemDidPlayToEndTimeNotification
	    object:self.item];
	[NSNotificationCenter.defaultCenter addObserver:self selector:@selector(broke:)
	    name:AVPlayerItemFailedToPlayToEndTimeNotification object:self.item];
	[NSNotificationCenter.defaultCenter addObserver:self selector:@selector(away)
	    name:UIApplicationDidEnterBackgroundNotification object:nil];
	self.ticker = [self.player addPeriodicTimeObserverForInterval:CMTimeMake(1, 2) queue:dispatch_get_main_queue()
	    usingBlock:^(CMTime t) { (void)t; [me tick]; }];
	UIApplication.sharedApplication.idleTimerDisabled = YES;
	if (self.start > 0) {
		[self.player seekToTime:CMTimeMakeWithSeconds(self.start, 600) toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero];
	}
	[self.player play];
}

- (void)dealloc
{
	/* made but never shown: nothing was set up */
	if (self.player) {
		[self.item removeObserver:self forKeyPath:@"status"];
		[self.player removeObserver:self forKeyPath:@"timeControlStatus"];
		[self.player removeTimeObserver:self.ticker];
		[NSNotificationCenter.defaultCenter removeObserver:self];
	}
}

- (double)position { return self.target >= 0 ? self.target : MAX(0, CMTimeGetSeconds(self.player.currentTime)); }
- (double)length { double d = CMTimeGetSeconds(self.item.duration); return isfinite(d) ? d : 0; }

- (void)tell:(PlayerEvent)event
{
	if (self.stopped) {
		return;
	}
	self.stopped = event == PlayerStopped;
	self.told = CACurrentMediaTime();
	if (self.event) {
		self.event(event, self.position, self.paused);
	}
}

- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context
{
	(void)path; (void)object; (void)change; (void)context;
	dispatch_async(dispatch_get_main_queue(), ^{ [self changed]; });
}

- (void)changed
{
	if (self.item.status == AVPlayerItemStatusFailed) {
		[self fail:self.item.error];
	} else if (self.item.status == AVPlayerItemStatusReadyToPlay && !self.started) {
		self.started = YES;
		self.began = CACurrentMediaTime();
		if (self.subtitled) {
			[self showSubtitles];
		}
		CGSize s = self.item.presentationSize;
		NSLog(@"player: ready: %.0f x %.0f, %.0f s", s.width, s.height, self.length);
		[self tell:PlayerStarted];
		[self showFor:4];
	}
	if (self.player.timeControlStatus == AVPlayerTimeControlStatusWaitingToPlayAtSpecifiedRate && self.note.text.length == 0) {
		[self.wait startAnimating];
	} else {
		[self.wait stopAnimating];
	}
}

- (void)showSubtitles
{
	__weak PlayerController *me = self;
	[self.item.asset loadMediaSelectionGroupForMediaCharacteristic:AVMediaCharacteristicLegible
	    completionHandler:^(AVMediaSelectionGroup *g, NSError *e) {
		(void)e;
		for (AVMediaSelectionOption *o in g.options) {
			if (![o.mediaType isEqual:AVMediaTypeClosedCaption]) {
				dispatch_async(dispatch_get_main_queue(), ^{ [me.item selectMediaOption:o inMediaSelectionGroup:g]; });
				return;
			}
		}
	}];
}

- (void)fail:(NSError *)e
{
	NSError *under = e.userInfo[NSUnderlyingErrorKey];
	NSLog(@"player: %@ (%@ %ld, under it %@ %ld)", e.localizedDescription, e.domain, (long)e.code, under.domain, (long)under.code);
	[self.wait stopAnimating];
	self.note.text = [NSString stringWithFormat:@"This can't be played here.\n\n%@\n\nMenu: back", e.localizedDescription ?: @""];
}

- (void)broke:(NSNotification *)n { [self fail:n.userInfo[AVPlayerItemFailedToPlayToEndTimeErrorKey]]; }

- (void)tick
{
	double at = self.position, all = self.length;
	self.now.text = clock_text(at);
	self.total.text = all > 0 ? clock_text(all) : @"";
	self.fill.frame = CGRectMake(0, 0, all > 0 ? 1740 * MIN(1, at / all) : 0, 10);
	if (self.started && !self.paused && CACurrentMediaTime() - self.told >= 10) {
		[self tell:PlayerProgress];
	}
}

- (void)showFor:(double)seconds
{
	self.panel.hidden = NO;
	[self.hide invalidate];
	if (self.artwork || self.paused) {
		return;                 /* with nothing else to look at, it stays */
	}
	__weak PlayerController *me = self;
	self.hide = [NSTimer scheduledTimerWithTimeInterval:seconds repeats:NO block:^(NSTimer *t) { (void)t; me.panel.hidden = YES; }];
}

/* presses in a row add up, and one seek is made when they stop */
- (void)jumpBy:(double)seconds
{
	if (!self.started) {
		return;
	}
	double all = self.length;
	self.target = MAX(0, self.position + seconds);
	if (all > 0) {
		self.target = MIN(self.target, MAX(0, all - 2));
	}
	[self tick];
	[self showFor:4];
	[self.jump invalidate];
	__weak PlayerController *me = self;
	self.jump = [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:NO block:^(NSTimer *t) {
		(void)t;
		double to = me.target;
		/*
		 * Exact: for one with room, the system looks for the nearest key frame, and in a file with a sound track that
		 * hangs here (mediaplaybackd waits for another process until its watchdog ends it).
		 */
		[me.player seekToTime:CMTimeMakeWithSeconds(to, 600) toleranceBefore:kCMTimeZero toleranceAfter:kCMTimeZero
		    completionHandler:^(BOOL done) {
			(void)done;
			dispatch_async(dispatch_get_main_queue(), ^{
				if (me.target == to) {
					me.target = -1;
					[me tell:PlayerProgress];
				}
			});
		}];
	}];
}

- (void)toggle
{
	self.paused = !self.paused;
	if (self.paused) {
		[self.player pause];
	} else {
		[self.player play];
	}
	[self showFor:3];
	if (self.started) {
		[self tell:PlayerProgress];
	}
}

- (void)away
{
	if (!self.paused) {
		[self toggle];
	}
}

- (void)chooseTrack
{
	if (self.tracks) {
		self.tracks(self);
		return;
	}
	NSMutableArray *names = [NSMutableArray array], *picks = [NSMutableArray array];
	AVAsset *asset = self.item.asset;
	for (AVMediaCharacteristic kind in @[AVMediaCharacteristicAudible, AVMediaCharacteristicLegible]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		AVMediaSelectionGroup *g = [asset mediaSelectionGroupForMediaCharacteristic:kind];
#pragma clang diagnostic pop
		BOOL text = kind == AVMediaCharacteristicLegible;
		if (!g || (!text && g.options.count < 2)) {
			continue;
		}
		AVMediaSelectionOption *on = [self.item.currentMediaSelection selectedMediaOptionInMediaSelectionGroup:g];
		__weak AVPlayerItem *item = self.item;
		if (text) {
			[names addObject:on ? @"Subtitles: off" : @"\u2713 Subtitles: off"];
			[picks addObject:^{ [item selectMediaOption:nil inMediaSelectionGroup:g]; }];
		}
		for (AVMediaSelectionOption *o in g.options) {
			[names addObject:[NSString stringWithFormat:@"%@%@: %@", o == on ? @"\u2713 " : @"", text ? @"Subtitles" : @"Sound", o.displayName]];
			[picks addObject:^{ [item selectMediaOption:o inMediaSelectionGroup:g]; }];
		}
	}
	if (!names.count) {
		[self showFor:4];
		return;
	}
	choose(self, @"Sound and subtitles", names, ^(NSUInteger i) { ((void (^)(void))picks[i])(); });
}

- (BOOL)press:(UIPressType)type
{
	switch (type) {
	case UIPressTypeSelect:
	case UIPressTypePlayPause: [self toggle]; return YES;
	case UIPressTypeLeftArrow: [self jumpBy:-10]; return YES;
	case UIPressTypeRightArrow: [self jumpBy:10]; return YES;
	case UIPressTypeUpArrow:
	case UIPressTypeDownArrow: [self chooseTrack]; return YES;
	case UIPressTypeMenu: [self close:nil]; return YES;
	default: return NO;
	}
}

- (void)close:(PlayerController *)next
{
	if (self.stopped) {
		return;
	}
	[self tell:PlayerStopped];
	[self.hide invalidate];
	[self.jump invalidate];
	[self.player pause];
	UIApplication.sharedApplication.idleTimerDisabled = NO;
	UIViewController *below = self.presentingViewController;
	[below dismissViewControllerAnimated:NO completion:^{
		if (next) {
			[below presentViewController:next animated:NO completion:nil];
		}
	}];
	[self.player replaceCurrentItemWithPlayerItem:nil];
}

- (void)ended
{
	/* with no sound output (hdmiaudio=0, or a DVI screen) the system runs through something with only sound at once */
	BOOL ran = self.began && CACurrentMediaTime() - self.began < MIN(3, self.length / 2);
	NSLog(@"player: at the end%s", ran ? ", at once" : "");
	if (self.artwork && ran && !AVAudioSession.sharedInstance.currentRoute.outputs.count) {
		self.note.frame = CGRectMake(260, 100, 1400, 660);
		self.art.hidden = YES;
		self.note.text = @"There is no sound output, so music can't be played.\n\nMenu: back";
		return;
	}
	[self close:self.next ? self.next() : nil];
}

@end
