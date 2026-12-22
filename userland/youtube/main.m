/*
 * TubeTV: youtube.com/tv, YouTube's own page for televisions, in a web view.
 *
 * tvOS has WebKit, but not in its SDK: the framework is loaded by path and the few classes used are declared here.
 * The page gives its television interface only to browsers of televisions, by User-Agent. A web view takes no
 * remote on tvOS, so each press becomes the keyboard event the page listens for. Menu is the page's Back;
 * pressed three times quickly, it leaves the app (or held, which the port's keys can't be: libtvpi sends taps).
 *
 * tvOS's WebKit is built without Media Source Extensions, so YouTube's player falls back to its plain MP4 file: H.264 of
 * 640x360 with AAC, which Apple's software decoder plays (the Pi's own video decoder has no driver here).
 *
 * Environment (boot-arg exec_env=TubeTV:NAME=VALUE): TUBE_URL (another page), TUBE_UA (another User-Agent).
 */
#import "../common/press.h"
#import <QuartzCore/QuartzCore.h>
#import <dlfcn.h>

@interface WKUserScript : NSObject
- (instancetype)initWithSource:(NSString *)source injectionTime:(NSInteger)time forMainFrameOnly:(BOOL)mainOnly;
@end
@interface WKUserContentController : NSObject
- (void)addUserScript:(WKUserScript *)script;
- (void)addScriptMessageHandler:(id)handler name:(NSString *)name;
@end
@interface WKWebViewConfiguration : NSObject
@property (nonatomic) WKUserContentController *userContentController;
@property (nonatomic) BOOL allowsInlineMediaPlayback;
@property (nonatomic) NSUInteger mediaTypesRequiringUserActionForPlayback;
@end
@interface WKWebView : UIView
- (instancetype)initWithFrame:(CGRect)frame configuration:(WKWebViewConfiguration *)configuration;
- (id)loadRequest:(NSURLRequest *)request;
- (id)reload;
- (void)evaluateJavaScript:(NSString *)js completionHandler:(void (^)(id, NSError *))done;
@property (nonatomic, copy) NSString *customUserAgent;
@property (nonatomic, weak) id navigationDelegate, UIDelegate;
@property (nonatomic, readonly) UIScrollView *scrollView;
@property (nonatomic, readonly) NSURL *URL;
@end

static NSString *
env(const char *name, NSString *otherwise)
{
	const char *v = getenv(name);
	return v && *v ? @(v) : otherwise;
}

static NSString *const page_script =
    @"(() => {"
    "const say = (...a) => { try { webkit.messageHandlers.tube.postMessage(a.map(String).join(' ')); } catch (e) {} };"
    "say('page', location.href);"
    "addEventListener('error', e => say('error:', e.message, e.filename + ':' + e.lineno));"
    "addEventListener('unhandledrejection', e => say('rejection:', e.reason));"
    "const was = console.error; console.error = (...a) => { say('console:', ...a); was.apply(console, a); };"
    /* the state of a video as it changes, for the log */
    "for (const n of ['playing', 'waiting', 'stalled', 'error', 'loadedmetadata']) document.addEventListener(n, e => {"
    "  const v = e.target; if (!(v instanceof HTMLVideoElement)) return; const q = v.getVideoPlaybackQuality();"
    "  say('video', n, v.videoWidth + 'x' + v.videoHeight, 'at', v.currentTime.toFixed(1), 'frames', q.totalVideoFrames,"
    "    'dropped', q.droppedVideoFrames, v.error ? 'error ' + v.error.code + ' ' + v.error.message : ''); }, true);"
    /* a press of the remote */
    "window.__tubeKey = (type, code, key) => { const e = new KeyboardEvent(type, { key, bubbles: true, cancelable: true });"
    "  for (const p of ['keyCode', 'which']) Object.defineProperty(e, p, { get: () => code });"
    "  (document.activeElement || document.body || document).dispatchEvent(e); };"
    "})();";

@interface TubeViewController : UIViewController
@property (nonatomic) WKWebView *web;
@property (nonatomic) UILabel *status;
@property (nonatomic) NSTimer *repeat;
@property (nonatomic) NSUInteger crashes, menus;
@property (nonatomic) CFTimeInterval menu_at, menu_down;
@end

/* the whole screen, with the focus: the presses come here, not to the web view under it */
@interface TubeRemoteView : UIView
@property (nonatomic, weak) TubeViewController *owner;
@end

@implementation TubeViewController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = UIColor.blackColor;

	if (dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW) != NULL) {
		[self makeWebView];
	}
	self.status = [[UILabel alloc] initWithFrame:self.view.bounds];
	self.status.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
	self.status.textAlignment = NSTextAlignmentCenter;
	self.status.numberOfLines = 0;
	self.status.font = [UIFont systemFontOfSize:40];
	self.status.textColor = [UIColor colorWithWhite:1 alpha:0.7];
	self.status.text = self.web ? @"Loading youtube.com/tv\u2026" : @"This tvOS has no WebKit";
	[self.view addSubview:self.status];

	TubeRemoteView *remote = [[TubeRemoteView alloc] initWithFrame:self.view.bounds];
	remote.autoresizingMask = self.status.autoresizingMask;
	remote.owner = self;
	[self.view addSubview:remote];
	[self load];
}

- (void)makeWebView
{
	WKWebViewConfiguration *config = [NSClassFromString(@"WKWebViewConfiguration") new];
	config.allowsInlineMediaPlayback = YES;
	config.mediaTypesRequiringUserActionForPlayback = 0;
	[config.userContentController addUserScript:[[NSClassFromString(@"WKUserScript") alloc] initWithSource:page_script
	    injectionTime:0 forMainFrameOnly:YES]];
	[config.userContentController addScriptMessageHandler:self name:@"tube"];

	self.web = [[NSClassFromString(@"WKWebView") alloc] initWithFrame:self.view.bounds configuration:config];
	self.web.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
	self.web.customUserAgent = env("TUBE_UA", @"Mozilla/5.0 (PS4; Leanback Shell) Cobalt/26.lts.0-qa; compatible; TubeTV/1.0");
	self.web.navigationDelegate = self;
	self.web.UIDelegate = self;
	self.web.userInteractionEnabled = NO;
	self.web.opaque = NO;
	self.web.backgroundColor = UIColor.blackColor;
	/* a television's page fills the screen: no safe area */
	self.web.scrollView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
	[self.view addSubview:self.web];
}

- (void)load
{
	NSURL *url = [NSURL URLWithString:env("TUBE_URL", @"https://www.youtube.com/tv")];
	NSLog(@"TubeTV: load %@", url);
	[self.web loadRequest:[NSURLRequest requestWithURL:url]];
}

- (void)failed:(NSString *)why
{
	NSLog(@"TubeTV: %@", why);
	self.status.hidden = NO;
	self.status.text = [why stringByAppendingString:@"\n\nPlay/Pause: try again"];
}

/* WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler */

- (void)webView:(id)web didFinishNavigation:(id)navigation
{
	(void)navigation;
	NSLog(@"TubeTV: loaded %@", [web URL]);
	self.status.hidden = YES;
}

- (void)webView:(id)web didFailProvisionalNavigation:(id)navigation withError:(NSError *)error
{
	(void)web; (void)navigation;
	if (error.code != NSURLErrorCancelled) {
		[self failed:error.localizedDescription];
	}
}

- (void)webView:(id)web didFailNavigation:(id)navigation withError:(NSError *)error
{
	[self webView:web didFailProvisionalNavigation:navigation withError:error];
}

- (void)webViewWebContentProcessDidTerminate:(id)web
{
	(void)web;
	if (++self.crashes <= 3) {
		NSLog(@"TubeTV: the page's process ended (%lu): loading again", (unsigned long)self.crashes);
		[self load];
	} else {
		[self failed:@"The page's process keeps ending"];
	}
}

/* the page's own "exit": back to the Home screen */
- (void)webViewDidClose:(id)web
{
	(void)web;
	[self leave];
}

- (void)userContentController:(id)controller didReceiveScriptMessage:(id)message
{
	(void)controller;
	NSLog(@"TubeTV: %@", [message valueForKey:@"body"]);
}

- (void)leave
{
	NSLog(@"TubeTV: leaving");
	SEL suspend = NSSelectorFromString(@"suspend");
	if ([UIApplication.sharedApplication respondsToSelector:suspend]) {
		((void (*)(id, SEL))[UIApplication.sharedApplication methodForSelector:suspend])(UIApplication.sharedApplication, suspend);
	}
}

/* the remote */

- (void)send:(NSString *)type code:(int)code key:(NSString *)key
{
	NSData *json = [NSJSONSerialization dataWithJSONObject:@[key] options:0 error:nil];
	NSString *list = [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding];
	[self.web evaluateJavaScript:[NSString stringWithFormat:@"window.__tubeKey && __tubeKey('%@', %d, %@[0])", type, code, list]
	    completionHandler:nil];
}

- (BOOL)press:(UIPress *)press down:(BOOL)down
{
	UIPressType type = press_type(press);
	int code = 0;
	NSString *key = nil;
	BOOL repeats = NO;

	switch (type) {
	case UIPressTypeLeftArrow: code = 37; key = @"ArrowLeft"; repeats = YES; break;
	case UIPressTypeUpArrow: code = 38; key = @"ArrowUp"; repeats = YES; break;
	case UIPressTypeRightArrow: code = 39; key = @"ArrowRight"; repeats = YES; break;
	case UIPressTypeDownArrow: code = 40; key = @"ArrowDown"; repeats = YES; break;
	case UIPressTypeSelect: code = 13; key = @"Enter"; break;
	case UIPressTypeMenu: code = 27; key = @"Escape"; break;
	case UIPressTypePlayPause: code = 179; key = @"MediaPlayPause"; break;
	default: {
		/* a keyboard's letters, for the search page */
		NSString *s = press.key.characters;
		if (s.length != 1) {
			return NO;
		}
		unichar c = [s.uppercaseString characterAtIndex:0];
		code = c == 0x7f ? 8 : c;
		key = c == 0x7f || c == 8 ? @"Backspace" : s;
	}
	}
	/*
	 * Menu is the page's Back, but its first screens don't answer it, and the port's Home key comes as Menu too: held
	 * for a second, or pressed three times within two, it leaves the app whatever the page thinks.
	 */
	if (type == UIPressTypeMenu) {
		/* when it was pressed, not when a busy main thread got to it */
		CFTimeInterval now = press.timestamp;
		if (down) {
			self.menus = now - self.menu_at < 2 && self.menus ? self.menus + 1 : 1;
			if (self.menus == 1) {
				self.menu_at = now;
			}
			self.menu_down = now;
		}
		if (self.menus >= 3 || (!down && now - self.menu_down >= 1)) {
			self.menus = 0;
			[self leave];
			return YES;
		}
	}
	if (down && !self.status.hidden && (type == UIPressTypePlayPause || type == UIPressTypeMenu)) {
		/* nothing loaded: there is no page to ask */
		if (type == UIPressTypeMenu) {
			[self leave];
		} else {
			self.status.text = @"Loading\u2026";
			self.crashes = 0;
			[self load];
		}
		return YES;
	}
	[self.repeat invalidate];
	self.repeat = nil;
	[self send:down ? @"keydown" : @"keyup" code:code key:key];
	if (down && repeats) {
		__weak TubeViewController *me = self;
		self.repeat = [NSTimer scheduledTimerWithTimeInterval:0.15 repeats:YES block:^(NSTimer *t) {
			(void)t;
			[me send:@"keydown" code:code key:key];
		}];
		self.repeat.fireDate = [NSDate dateWithTimeIntervalSinceNow:0.5];
	}
	return YES;
}

@end

@implementation TubeRemoteView

- (BOOL)canBecomeFocused
{
	return YES;
}

- (void)handle:(NSSet<UIPress *> *)presses down:(BOOL)down rest:(void (^)(NSSet *))rest
{
	NSMutableSet *others = [NSMutableSet set];
	for (UIPress *p in presses) {
		if (![self.owner press:p down:down]) {
			[others addObject:p];
		}
	}
	if (others.count) {
		rest(others);
	}
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	[self handle:presses down:YES rest:^(NSSet *s) { [super pressesBegan:s withEvent:event]; }];
}

- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	[self handle:presses down:NO rest:^(NSSet *s) { [super pressesEnded:s withEvent:event]; }];
}

- (void)pressesCancelled:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	[self handle:presses down:NO rest:^(NSSet *s) { [super pressesCancelled:s withEvent:event]; }];
}

@end

@interface TubeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic) UIWindow *window;
@end

@implementation TubeSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	(void)session; (void)options;
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	self.window.rootViewController = [TubeViewController new];
	[self.window makeKeyAndVisible];
}

@end

@interface TubeAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation TubeAppDelegate
@end

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([TubeAppDelegate class]));
	}
}
