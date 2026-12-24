/*
 * What FilesTV and JellyTV share: an on-screen keyboard (a keyboard's letters don't reach apps on this port: libtvpi
 * makes remote buttons of some and drops the rest), a sign-in form, a view that hands on the remote's presses, and a
 * place for a password or token.
 */
#import <UIKit/UIKit.h>

/* A focusable view that covers a screen and gives each press to a block; what the block refuses goes on as usual. */
@interface PressView : UIView
@property (nonatomic, copy) BOOL (^pressed)(UIPressType type);
@end

@interface KeyboardController : UIViewController
/* done gets the text, or nil when Menu closed the keyboard */
+ (void)askFrom:(UIViewController *)from title:(NSString *)title text:(NSString *)text secure:(BOOL)secure
    done:(void (^)(NSString *text))done;
@end

@interface FormField : NSObject
@property (nonatomic, copy) NSString *key, *title, *value, *placeholder;
@property (nonatomic) BOOL secure;
+ (instancetype)key:(NSString *)key title:(NSString *)title value:(NSString *)value placeholder:(NSString *)placeholder
    secure:(BOOL)secure;
@end

/* Rows that open the keyboard, then buttons. A button's block gets the values by key. */
@interface FormController : UITableViewController
@property (nonatomic, copy) NSString *note;                     /* shown under the rows; errors go here too */
- (instancetype)initWithTitle:(NSString *)title fields:(NSArray<FormField *> *)fields;
- (void)addButton:(NSString *)title action:(void (^)(FormController *form, NSDictionary<NSString *, NSString *> *values))action;
- (void)say:(NSString *)note busy:(BOOL)busy;                  /* busy: the rows take no Select */
@end

/* The keychain; or, where it refuses (this port has no real one), the app's preferences, which anybody with the drive can read. */
NSString *secret_get(NSString *name);
void secret_set(NSString *name, NSString *value);               /* nil: forget it */

void say(UIViewController *from, NSString *title, NSString *text);
void choose(UIViewController *from, NSString *title, NSArray<NSString *> *choices, void (^chosen)(NSUInteger index));
/* a button with no blur behind it: the system's keep an old picture of what they lie on, or are white on white, here */
UIButton *plain_button(NSString *title, void (^act)(void));
UIWindow *app_window(UIScene *scene, UIViewController *root);   /* in a navigation controller, dark */
