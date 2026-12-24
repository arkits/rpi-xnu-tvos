/* What a file is by its name, and the screens that show it. */
#import <UIKit/UIKit.h>
#import "smb.h"
#import "../common/player.h"

typedef NS_ENUM(int, FileKind) { FileOther, FileImage, FileVideo, FileAudio, FileText, FilePDF, FileNoDecoder };

FileKind file_kind(NSString *name);
NSString *file_size(uint64_t bytes);

/* Pictures: Left and Right through all of the folder's, Play/Pause: a slide show. */
@interface PictureController : UIViewController
- (instancetype)initWithLogin:(SMBLogin *)login share:(NSString *)share paths:(NSArray<NSString *> *)paths at:(NSUInteger)index;
@end

/* Text and PDF. Text: Up, Down. PDF: Left, Right for pages; Select: the width of the screen, then Up, Down. */
@interface DocumentController : UIViewController
- (instancetype)initWithLogin:(SMBLogin *)login share:(NSString *)share path:(NSString *)path pdf:(BOOL)pdf;
@end

/* Video, or sound (that goes on with the next of paths) */
PlayerController *file_player(SMBLogin *login, NSString *share, NSArray<NSString *> *paths, NSUInteger index, BOOL sound);
