/*
 * A player for video and sound, on AVPlayer with controls of its own: AVKit's expects a remote's touch surface.
 *   Select, Play/Pause: pause or play      Left, Right: 10 s back or on, and further each press while held down in a row
 *   Up, Down: sound and subtitle tracks    Menu: leave
 */
#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>

typedef NS_ENUM(int, PlayerEvent) { PlayerStarted, PlayerProgress, PlayerStopped };

@interface PlayerController : UIViewController
- (instancetype)initWithAsset:(AVAsset *)asset title:(NSString *)title subtitle:(NSString *)subtitle start:(double)seconds;
/* on the main queue; Progress comes every 10 s and at each pause. Stopped comes once. */
@property (nonatomic, copy) void (^event)(PlayerEvent event, double position, BOOL paused);
/* at the end: the next thing to play, or nil (then the player closes) */
@property (nonatomic, copy) PlayerController *(^next)(void);
/* Up and Down, where the tracks of the stream aren't all there is to choose from (a server converts one of each) */
@property (nonatomic, copy) void (^tracks)(PlayerController *player);
@property (nonatomic) BOOL subtitled;                           /* show the stream's subtitles from the start */
@property (nonatomic, readonly) double position;
- (void)close:(PlayerController *)next;                         /* and play that one, unless nil */
@property (nonatomic) id keep;                                  /* something to hold while playing (a resource loader) */
@property (nonatomic) UIImage *artwork;                         /* for sound */
@end
