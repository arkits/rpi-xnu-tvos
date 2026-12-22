#import <UIKit/UIKit.h>

/* A page of text, made anew every second while it is on the screen, and what Select does on it. */
@interface DebugPage : NSObject
@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy) NSString *hint;                     /* what Select does; nil: nothing */
@property (nonatomic, copy) NSString *(^text)(void);            /* called off the main thread */
@property (nonatomic, copy) void (^select)(UIViewController *);
@end

NSArray<DebugPage *> *debug_pages(void);
