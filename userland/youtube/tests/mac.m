/*
 * TubeTV's web part on the Mac: the same page, script (../web/mse.js) and media engine (../mse.m), in a window behind the
 * others and without sound, to try them without tvOS.
 * usage: mac URL        commands on the standard input, a line each:
 *   key N          a press of a key (13 Enter, 27 Back, 37-40 Left Up Right Down, 179 Play/Pause)
 *   js CODE        its value is written out
 *   shot FILE.png  a picture of the page over the film
 *   wait SECONDS, quit
 * env: MSE=native (WebKit's own MediaSource, to compare with), SOUND=1, TUBE_UA, TUBE_MAX_HEIGHT, TUBE_MAX_FPS
 */
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import "../mse.h"
#import "../page.h"

@interface T : NSObject <WKScriptMessageHandler, WKNavigationDelegate>
@end
@implementation T
- (void)userContentController:(WKUserContentController *)c didReceiveScriptMessage:(WKScriptMessage *)m
{
	(void)c;
	printf("page: %.400s\n", [[m.body description] UTF8String]);
}
- (void)webView:(WKWebView *)w didFinishNavigation:(WKNavigation *)n
{
	(void)n;
	printf("loaded %s\n", w.URL.absoluteString.UTF8String);
}
- (void)webView:(WKWebView *)w didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e
{
	(void)w; (void)n;
	printf("failed: %s\n", e.localizedDescription.UTF8String);
}
@end

static void
spin(double seconds)
{
	NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
	do {
		@autoreleasepool {
			NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]
			    inMode:NSDefaultRunLoopMode dequeue:YES];
			if (e) {
				[NSApp sendEvent:e];
			}
		}
	} while (until.timeIntervalSinceNow > 0);
}

static void
shot(WKWebView *web, TubeMedia *media, NSString *file)
{
	__block BOOL done = NO;
	[web takeSnapshotWithConfiguration:nil completionHandler:^(NSImage *page, NSError *err) {
		(void)err;
		CGSize size = web.bounds.size;
		CGContextRef c = CGBitmapContextCreate(NULL, size.width, size.height, 8, 0,
		    CGColorSpaceCreateWithName(kCGColorSpaceSRGB), (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
		CGContextSetRGBFillColor(c, 0, 0, 0, 1);
		CGContextFillRect(c, CGRectMake(0, 0, size.width, size.height));
		CGImageRef film = [media copyPicture];
		if (film) {
			CGContextDrawImage(c, media.frame, film);
			printf("film: %zu x %zu at %s\n", CGImageGetWidth(film), CGImageGetHeight(film), NSStringFromRect(media.frame).UTF8String);
		}
		CGImageRef over = [page CGImageForProposedRect:NULL context:nil hints:nil];
		if (over) {
			CGContextDrawImage(c, CGRectMake(0, 0, size.width, size.height), over);
		}
		CGImageRef all = CGBitmapContextCreateImage(c);
		[[[[NSBitmapImageRep alloc] initWithCGImage:all] representationUsingType:NSBitmapImageFileTypePNG properties:@{}]
		    writeToFile:file atomically:YES];
		printf("shot %s\n", file.UTF8String);
		done = YES;
	}];
	while (!done) {
		spin(0.05);
	}
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 2) {
			fprintf(stderr, "usage: mac URL\n");
			return 2;
		}
		setvbuf(stdout, NULL, _IOLBF, 0);
		[NSApplication sharedApplication];
		NSApp.activationPolicy = NSApplicationActivationPolicyAccessory;
		NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1280, 720)
		    styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
		win.backgroundColor = NSColor.blackColor;
		NSView *root = win.contentView;
		root.wantsLayer = YES;
		T *t = [T new];
		WKWebViewConfiguration *config = [WKWebViewConfiguration new];
		config.websiteDataStore = [WKWebsiteDataStore dataStoreForIdentifier:
		    [[NSUUID alloc] initWithUUIDString:@"7B5C1D1E-2F0A-4B6E-9C55-7475626574E5"]];
		config.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
		[config.userContentController addScriptMessageHandler:t name:@"tube"];
		[config.userContentController addUserScript:[[WKUserScript alloc] initWithSource:page_script
		    injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
		TubeMedia *media = nil;
		BOOL native = getenv("MSE") && !strcmp(getenv("MSE"), "native");
		if (!native) {
			NSString *js = [NSString stringWithContentsOfFile:[[@(__FILE__) stringByDeletingLastPathComponent]
			    stringByAppendingPathComponent:@"../web/mse.js"] encoding:NSUTF8StringEncoding error:nil];
			if (js == nil) {
				fprintf(stderr, "no web/mse.js\n");
				return 1;
			}
			media = [[TubeMedia alloc] initWithParent:root.layer script:js];
			media.silent = getenv("SOUND") == NULL;
			[media install:config];
		}
		WKWebView *web = [[WKWebView alloc] initWithFrame:root.bounds configuration:config];
		web.customUserAgent = getenv("TUBE_UA") ? @(getenv("TUBE_UA")) : page_agent;
		web.navigationDelegate = t;
		[web setValue:@NO forKey:@"drawsBackground"];
		[root addSubview:web];
		media.web = web;
		[win orderBack:nil];
		[web loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@(argv[1])]]];
		__block BOOL quit = NO;
		dispatch_queue_t in = dispatch_queue_create("commands", NULL);
		dispatch_async(in, ^{
			char line[4000];
			while (fgets(line, sizeof(line), stdin)) {
				NSString *l = [@(line) stringByTrimmingCharactersInSet:NSCharacterSet.newlineCharacterSet];
				NSRange r = [l rangeOfString:@" "];
				NSString *what = r.length ? [l substringToIndex:r.location] : l, *arg = r.length ? [l substringFromIndex:r.location + 1] : @"";
				if ([what isEqual:@"wait"]) {
					usleep((useconds_t)(arg.doubleValue * 1e6));
				} else if ([what isEqual:@"quit"]) {
					break;
				}
				dispatch_async(dispatch_get_main_queue(), ^{
					if ([what isEqual:@"key"]) {
						int k = arg.intValue;
						[web evaluateJavaScript:[NSString stringWithFormat:@"__tubeKey('keydown',%d,'k')", k] completionHandler:nil];
						dispatch_after(dispatch_time(0, 80 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
							[web evaluateJavaScript:[NSString stringWithFormat:@"__tubeKey('keyup',%d,'k')", k] completionHandler:nil];
						});
					} else if ([what isEqual:@"js"]) {
						[web evaluateJavaScript:arg completionHandler:^(id v, NSError *err) {
							printf("js: %s\n", [[(v ?: err.userInfo[@"WKJavaScriptExceptionMessage"] ?: err ?: @"undefined") description] UTF8String]);
						}];
					} else if ([what isEqual:@"shot"]) {
						CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopDefaultMode, ^{ shot(web, media, arg); });
					}
				});
			}
			quit = YES;
		});
		while (!quit) {
			spin(0.1);
		}
		spin(0.5);
		[media close];
	}
	return 0;
}
