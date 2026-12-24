#import <UIKit/UIKit.h>

/* Decodes the test films in the app's bundle, in the background; the text so far. */
void video_test(void);
NSString *video_test_text(void);

/* Plays them on the screen, one after the other, and counts what the player drops. DEBUG_FILMS="URL URL" in the
 * environment: those instead. */
void films_play(UIViewController *from);
NSString *films_text(void);
