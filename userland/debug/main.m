/*
 * DebugTV: what the Pi and tvOS on it are doing, and tests of its buttons and screen.
 * A list on the left; the page in focus on the right, made anew every second. pages.m has the pages of text.
 */
#import "pages.h"
#import "../common/press.h"
#import <QuartzCore/QuartzCore.h>

static UIFont *
mono(CGFloat size)
{
	return [UIFont monospacedSystemFontOfSize:size weight:UIFontWeightRegular];
}

static UILabel *
label(UIView *in, CGRect frame, CGFloat size)
{
	UILabel *l = [[UILabel alloc] initWithFrame:frame];
	l.font = mono(size);
	l.textColor = UIColor.whiteColor;
	l.numberOfLines = 0;
	[in addSubview:l];
	return l;
}

#pragma mark Full-screen tests

/* The whole screen, in focus, so every press comes here. Menu (Back, Escape) twice within a second leaves. */
@interface DebugTestView : UIView
@property (nonatomic, copy) void (^press)(UIPress *, BOOL down);
@property (nonatomic, copy) void (^leave)(void);
@property (nonatomic) CFTimeInterval menu_at;
@end

@implementation DebugTestView

- (BOOL)canBecomeFocused
{
	return YES;
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	(void)event;
	for (UIPress *p in presses) {
		self.press(p, YES);
		if (press_type(p) == UIPressTypeMenu) {
			CFTimeInterval now = CACurrentMediaTime();
			if (now - self.menu_at < 1) {
				self.leave();
			}
			self.menu_at = now;
		}
	}
}

- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	(void)event;
	for (UIPress *p in presses) {
		self.press(p, NO);
	}
}

- (void)pressesCancelled:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	[self pressesEnded:presses withEvent:event];
}

@end

@interface DebugTestController : UIViewController
@end

@implementation DebugTestController

- (void)loadView
{
	DebugTestView *v = [[DebugTestView alloc] initWithFrame:CGRectMake(0, 0, 1920, 1080)];
	__weak DebugTestController *me = self;
	v.backgroundColor = UIColor.blackColor;
	v.press = ^(UIPress *p, BOOL down) { [me press:p down:down]; };
	v.leave = ^{ [me dismissViewControllerAnimated:NO completion:nil]; };
	self.view = v;
}

- (void)press:(UIPress *)press down:(BOOL)down
{
	(void)press; (void)down;
}

@end

#pragma mark Buttons

@interface DebugButtonsController : DebugTestController
@property (nonatomic) NSArray<NSArray *> *known;                /* name, UIPressType */
@property (nonatomic) NSMutableDictionary<NSNumber *, UILabel *> *lamps;
@property (nonatomic) NSMutableDictionary<NSValue *, NSNumber *> *since;
@property (nonatomic) NSMutableArray<NSString *> *log;
@property (nonatomic) UILabel *text;
@property (nonatomic) NSUInteger count;
@end

@implementation DebugButtonsController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.known = @[@[@"Up", @(UIPressTypeUpArrow)], @[@"Down", @(UIPressTypeDownArrow)], @[@"Left", @(UIPressTypeLeftArrow)],
	    @[@"Right", @(UIPressTypeRightArrow)], @[@"Select", @(UIPressTypeSelect)], @[@"Menu", @(UIPressTypeMenu)],
	    @[@"Play/Pause", @(UIPressTypePlayPause)], @[@"Page Up", @(UIPressTypePageUp)], @[@"Page Down", @(UIPressTypePageDown)]];
	self.lamps = [NSMutableDictionary dictionary];
	self.since = [NSMutableDictionary dictionary];
	self.log = [NSMutableArray array];
	label(self.view, CGRectMake(90, 60, 1740, 50), 32).text = @"Press every button. Green: seen, yellow: held. Menu twice: leave.";
	for (NSUInteger i = 0; i < self.known.count; i++) {
		UILabel *l = label(self.view, CGRectMake(90 + (i % 3) * 270, 160 + (i / 3) * 110, 250, 90), 30);
		l.text = self.known[i][0];
		l.textAlignment = NSTextAlignmentCenter;
		l.backgroundColor = [UIColor colorWithWhite:0.2 alpha:1];
		self.lamps[self.known[i][1]] = l;
	}
	self.text = label(self.view, CGRectMake(960, 160, 900, 860), 24);
	self.text.text = @"No press yet";
	UILabel *home = label(self.view, CGRectMake(90, 520, 800, 200), 24);
	home.textColor = UIColor.lightGrayColor;
	home.text = @"A Home or Escape key arrives as Menu. Volume and power go to the system and are not seen here. "
	    "The log: t is the press's UIPressType, 0x a keyboard key's HID usage (page 7).";
}

- (void)press:(UIPress *)p down:(BOOL)down
{
	NSValue *id = [NSValue valueWithNonretainedObject:p];
	UILabel *lamp = self.lamps[@(press_type(p))];
	NSString *name = lamp.text ?: @"key", *line;

	if (down) {
		self.since[id] = @(CACurrentMediaTime());
		lamp.backgroundColor = [UIColor colorWithRed:0.7 green:0.55 blue:0 alpha:1];
		line = [NSString stringWithFormat:@"%4lu  %@ down", (unsigned long)++self.count, name];
	} else {
		double held = CACurrentMediaTime() - self.since[id].doubleValue;
		[self.since removeObjectForKey:id];
		lamp.backgroundColor = [UIColor colorWithRed:0.05 green:0.5 blue:0.2 alpha:1];
		line = [NSString stringWithFormat:@"      %@ up after %.0f ms", name, held * 1000];
	}
	line = [line stringByAppendingFormat:@"  t%ld", (long)p.type];
	if (p.key) {
		line = [line stringByAppendingFormat:@" 0x%02lx", (long)p.key.keyCode];
		NSString *c = p.key.characters;
		if (c.length == 1 && [c characterAtIndex:0] > ' ') {
			line = [line stringByAppendingFormat:@" '%@'", c];
		}
	}
	NSLog(@"DebugTV: button:%@", line);
	[self.log insertObject:line atIndex:0];
	if (self.log.count > 28) {
		[self.log removeLastObject];
	}
	self.text.text = [self.log componentsJoinedByString:@"\n"];
	self.text.frame = CGRectMake(960, 160, 900, [self.text sizeThatFits:CGSizeMake(900, CGFLOAT_MAX)].height);
}

@end

#pragma mark Screen

@interface DebugPatternView : UIView
@property (nonatomic) NSUInteger pattern;
@end

static NSString *const pattern_names[] = { @"Colour bars", @"Grey steps and gradients", @"Edges and grid", @"One-pixel lines",
	@"White", @"Red", @"Green", @"Blue", @"Black", @"Motion" };
enum { PATTERNS = sizeof(pattern_names) / sizeof(pattern_names[0]), MOTION = PATTERNS - 1 };

@implementation DebugPatternView

- (void)drawRect:(CGRect)rect
{
	(void)rect;
	CGContextRef c = UIGraphicsGetCurrentContext();
	CGFloat w = self.bounds.size.width, h = self.bounds.size.height;
	UIColor *plain[] = { UIColor.whiteColor, UIColor.redColor, UIColor.greenColor, UIColor.blueColor, UIColor.blackColor, UIColor.blackColor };

	switch (self.pattern) {
	case 0:
		for (int i = 0; i < 8; i++) {
			int v = 7 - i;          /* white yellow cyan green magenta red blue black */
			[[UIColor colorWithRed:(v >> 1) & 1 green:(v >> 2) & 1 blue:v & 1 alpha:1] setFill];
			CGContextFillRect(c, CGRectMake(i * w / 8, 0, w / 8 + 1, h));
		}
		break;
	case 1:
		for (int i = 0; i < 16; i++) {
			[[UIColor colorWithWhite:i / 15. alpha:1] setFill];
			CGContextFillRect(c, CGRectMake(i * w / 16, 0, w / 16 + 1, h / 5 + 1));
		}
		for (int row = 1; row < 5; row++) {
			for (int i = 0; i < 256; i++) {
				CGFloat v = i / 255.;
				[[UIColor colorWithRed:row == 1 || row == 2 ? v : 0 green:row == 1 || row == 3 ? v : 0
				    blue:row == 1 || row == 4 ? v : 0 alpha:1] setFill];
				CGContextFillRect(c, CGRectMake(i * w / 256, row * h / 5, w / 256 + 1, h / 5 + 1));
			}
		}
		break;
	case 2:
		[UIColor.blackColor setFill];
		CGContextFillRect(c, self.bounds);
		[[UIColor colorWithWhite:0.35 alpha:1] setStroke];
		for (CGFloat x = 0; x <= w; x += 120) {
			CGContextStrokeRect(c, CGRectMake(x, -1, 0.5, h + 2));
		}
		for (CGFloat y = 0; y <= h; y += 120) {
			CGContextStrokeRect(c, CGRectMake(-1, y, w + 2, 0.5));
		}
		/* the very edge, and 2.5%, 5% inside it: a television that cuts the picture hides the first */
		for (int i = 0; i < 3; i++) {
			[(@[UIColor.redColor, UIColor.yellowColor, UIColor.greenColor])[i] setStroke];
			CGContextStrokeRectWithWidth(c, CGRectInset(self.bounds, i * w * 0.025 + 1, i * h * 0.025 + 1), 2);
		}
		CGContextStrokeEllipseInRect(c, CGRectMake(w / 2 - 360, h / 2 - 360, 720, 720));
		break;
	case 3:
		[UIColor.blackColor setFill];
		CGContextFillRect(c, self.bounds);
		[UIColor.whiteColor setFill];
		for (CGFloat x = 0; x < w / 2; x += 2) {
			CGContextFillRect(c, CGRectMake(x, 0, 1, h));
		}
		for (CGFloat y = 0; y < h; y += 2) {
			CGContextFillRect(c, CGRectMake(w / 2, y, w / 2, 1));
		}
		break;
	default:
		[plain[self.pattern - 4] setFill];
		CGContextFillRect(c, self.bounds);
	}
}

@end

@interface DebugScreenController : DebugTestController
@property (nonatomic) DebugPatternView *pattern;
@property (nonatomic) UILabel *name;
@property (nonatomic) UIView *block;
@property (nonatomic) CADisplayLink *link;
@property (nonatomic) CFTimeInterval second, last;
@property (nonatomic) double longest;
@property (nonatomic) unsigned frames;
@end

@implementation DebugScreenController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.pattern = [[DebugPatternView alloc] initWithFrame:self.view.bounds];
	[self.view addSubview:self.pattern];
	self.block = [[UIView alloc] initWithFrame:CGRectMake(0, 440, 200, 200)];
	self.block.backgroundColor = UIColor.orangeColor;
	[self.view addSubview:self.block];
	self.name = label(self.view, CGRectMake(480, 960, 960, 60), 26);
	self.name.textAlignment = NSTextAlignmentCenter;
	self.name.backgroundColor = [UIColor colorWithWhite:0 alpha:1];
	[self show:0];
}

- (void)viewWillDisappear:(BOOL)animated
{
	[super viewWillDisappear:animated];
	[self.link invalidate];         /* it holds this controller */
	self.link = nil;
}

- (void)show:(NSUInteger)i
{
	self.pattern.pattern = i;
	[self.pattern setNeedsDisplay];
	self.name.text = [NSString stringWithFormat:@"%lu/%d %@  (Left/Right, Select hides this)", (unsigned long)i + 1, PATTERNS, pattern_names[i]];
	self.block.hidden = i != MOTION;
	[self.link invalidate];
	self.link = nil;
	if (i == MOTION) {
		self.name.hidden = NO;
		self.second = self.last = 0;
		self.link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick:)];
		[self.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
	}
}

/* counts this app's turns to draw: the window server may still show fewer frames than that */
- (void)tick:(CADisplayLink *)link
{
	CFTimeInterval now = link.timestamp;
	CGFloat w = self.view.bounds.size.width - 200, x = fmod(now * 600, 2 * w);
	self.block.frame = CGRectMake(x < w ? x : 2 * w - x, 440, 200, 200);
	if (self.second == 0) {
		self.second = self.last = now;
		self.frames = 0;
		self.longest = 0;
		return;
	}
	self.frames++;
	self.longest = fmax(self.longest, now - self.last);
	self.last = now;
	if (now - self.second >= 1) {
		self.name.text = [NSString stringWithFormat:@"Motion: %.1f display ticks/s, longest gap %.0f ms",
		    self.frames / (now - self.second), self.longest * 1000];
		NSLog(@"DebugTV: %@", self.name.text);
		self.second = now;
		self.frames = 0;
		self.longest = 0;
	}
}

- (void)press:(UIPress *)p down:(BOOL)down
{
	UIPressType type = press_type(p);
	if (!down) {
		return;
	}
	if (type == UIPressTypeRightArrow) {
		[self show:(self.pattern.pattern + 1) % PATTERNS];
	} else if (type == UIPressTypeLeftArrow) {
		[self show:(self.pattern.pattern + PATTERNS - 1) % PATTERNS];
	} else if (type == UIPressTypeSelect) {
		self.name.hidden = !self.name.hidden;
	}
}

@end

#pragma mark The list and its pages

@interface DebugViewController : UIViewController <UITableViewDataSource, UITableViewDelegate>
@property (nonatomic) NSArray<DebugPage *> *pages;
@property (nonatomic) NSInteger shown;
@property (nonatomic) UITableView *table;
@property (nonatomic) UILabel *heading, *body, *hint;
@property (nonatomic) NSTimer *timer;
@property (nonatomic) BOOL busy;
@end

@implementation DebugViewController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = [UIColor colorWithRed:0.04 green:0.07 blue:0.10 alpha:1];

	DebugPage *buttons = [DebugPage new], *screen = [DebugPage new];
	buttons.title = @"Buttons";
	buttons.text = ^{ return @"Shows every press of a remote, keyboard or the serial\nconsole's keys: which, how long, and its HID usage."; };
	buttons.hint = @"Select: start the test";
	buttons.select = ^(UIViewController *v) { [v presentViewController:[DebugButtonsController new] animated:NO completion:nil]; };
	screen.title = @"Screen";
	screen.text = ^{ return @"Colour bars, gradients, the picture's edges, one-pixel\nlines, plain colours, and motion with a frame counter."; };
	screen.hint = @"Select: start the test";
	screen.select = ^(UIViewController *v) { [v presentViewController:[DebugScreenController new] animated:NO completion:nil]; };
	NSMutableArray *all = [debug_pages() mutableCopy];
	[all insertObjects:@[buttons, screen] atIndexes:[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(2, 2)]];
	self.pages = all;

	self.table = [[UITableView alloc] initWithFrame:CGRectMake(80, 60, 420, 960) style:UITableViewStylePlain];
	self.table.dataSource = self;
	self.table.delegate = self;
	[self.table registerClass:UITableViewCell.class forCellReuseIdentifier:@"page"];
	[self.view addSubview:self.table];

	self.heading = label(self.view, CGRectMake(560, 60, 1280, 60), 44);
	self.body = label(self.view, CGRectMake(560, 150, 1290, 800), 25);
	self.hint = label(self.view, CGRectMake(560, 970, 1280, 50), 25);
	self.hint.textColor = [UIColor colorWithRed:0.4 green:0.9 blue:0.6 alpha:1];
	[self show:0];
}

- (void)viewDidAppear:(BOOL)animated
{
	[super viewDidAppear:animated];
	__weak DebugViewController *me = self;
	self.timer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer *t) { (void)t; [me refresh]; }];
}

- (void)viewWillDisappear:(BOOL)animated
{
	[super viewWillDisappear:animated];
	[self.timer invalidate];
	self.timer = nil;
}

- (void)show:(NSInteger)i
{
	self.shown = i;
	self.heading.text = self.pages[i].title;
	self.hint.text = self.pages[i].hint;
	self.body.text = @"\u2026";
	self.busy = NO;
	[self refresh];
}

- (void)refresh
{
	NSInteger i = self.shown;
	DebugPage *p = self.pages[i];
	BOOL first = [self.body.text isEqual:@"\u2026"];

	if (self.busy) {
		return;         /* the last one isn't ready: a slow page isn't asked twice */
	}
	self.busy = YES;
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		NSString *text = p.text();
		if (first) {
			NSLog(@"DebugTV: page %@:\n%@", p.title, text);
		}
		dispatch_async(dispatch_get_main_queue(), ^{
			if (self.shown != i) {
				return;
			}
			self.busy = NO;
			self.body.text = text;
			CGSize fit = [self.body sizeThatFits:CGSizeMake(1290, CGFLOAT_MAX)];
			self.body.frame = CGRectMake(560, 150, 1290, fmin(fit.height, 810));
		});
	});
}

- (NSInteger)tableView:(UITableView *)table numberOfRowsInSection:(NSInteger)section
{
	(void)table; (void)section;
	return self.pages.count;
}

- (UITableViewCell *)tableView:(UITableView *)table cellForRowAtIndexPath:(NSIndexPath *)path
{
	UITableViewCell *cell = [table dequeueReusableCellWithIdentifier:@"page" forIndexPath:path];
	UIListContentConfiguration *c = [UIListContentConfiguration cellConfiguration];
	c.text = self.pages[path.row].title;
	cell.contentConfiguration = c;
	return cell;
}

- (void)tableView:(UITableView *)table didUpdateFocusInContext:(UITableViewFocusUpdateContext *)context
    withAnimationCoordinator:(UIFocusAnimationCoordinator *)coordinator
{
	(void)table; (void)coordinator;
	NSIndexPath *next = context.nextFocusedIndexPath;
	if (next && next.row != self.shown) {
		[self show:next.row];
	}
}

- (void)tableView:(UITableView *)table didSelectRowAtIndexPath:(NSIndexPath *)path
{
	[table deselectRowAtIndexPath:path animated:NO];
	if (self.pages[path.row].select) {
		self.pages[path.row].select(self);
	}
}

@end

@interface DebugSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic) UIWindow *window;
@end

@implementation DebugSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	(void)session; (void)options;
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	self.window.rootViewController = [DebugViewController new];
	[self.window makeKeyAndVisible];
}

@end

@interface DebugAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation DebugAppDelegate
@end

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([DebugAppDelegate class]));
	}
}
