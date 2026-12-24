#import <UIKit/UIKit.h>

/* A page of text, made anew every second while it is on the screen, and what Select does on it. */
@interface DebugPage : NSObject
@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy) NSString *hint;                     /* what Select does; nil: nothing */
@property (nonatomic, copy) NSString *(^text)(void);            /* called off the main thread */
@property (nonatomic, copy) void (^select)(UIViewController *);
@end

/* The whole screen, in focus, so every press comes here. Menu (Back, Escape) twice within a second leaves. */
@interface DebugTestView : UIView
@property (nonatomic, copy) void (^press)(UIPress *, BOOL down);
@property (nonatomic, copy) void (^leave)(void);
@property (nonatomic) CFTimeInterval menu_at;
@end

@interface DebugTestController : UIViewController
- (void)press:(UIPress *)press down:(BOOL)down;
@end

NSArray<DebugPage *> *debug_pages(void);
