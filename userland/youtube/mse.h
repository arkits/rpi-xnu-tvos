/*
 * Media Source Extensions for a WebKit that has none (tvOS's): web/mse.js gives the page MediaSource and SourceBuffer, and
 * hands what the page appends to this; it is taken apart here (fmp4.h) and played by AVFoundation in a layer behind the
 * page. For tvOS (main.m) and the Mac (tests/mac.m).
 */
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>

@interface TubeMedia : NSObject
/* parent: where the picture's layer goes, under everything in it. script: web/mse.js */
- (instancetype)initWithParent:(CALayer *)parent script:(NSString *)script;
/* the script and its message handler, into a WKWebViewConfiguration */
- (void)install:(id)configuration;
/* the page is gone, or another one comes */
- (void)close;
/* the frame that is shown (tests) */
- (CGImageRef)copyPicture CF_RETURNS_RETAINED;
@property (nonatomic, weak) id web;             /* the WKWebView */
@property (nonatomic) BOOL silent;
@property (nonatomic, readonly) CGRect frame;   /* where the picture is, in the parent */
@end
