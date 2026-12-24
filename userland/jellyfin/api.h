/* Jellyfin's HTTP API, as much of it as JellyTV uses. Answers come on the main queue. */
#import <Foundation/Foundation.h>

@interface Jellyfin : NSObject
@property (nonatomic, copy) NSString *server;                   /* http://name:8096, no / at the end */
@property (nonatomic, copy) NSString *token, *user, *device;    /* user: its id */

- (instancetype)initWithServer:(NSString *)server device:(NSString *)device;
/* what people type: a name, name:port, an address with a path. Without a scheme it is http and port 8096. nil: no name in it */
+ (NSString *)serverFrom:(NSString *)text;
/* servers that answer Jellyfin's broadcast (UDP 7359): {Name, Address}. Waits: not on the main thread. */
+ (NSArray<NSDictionary *> *)serversWithin:(double)seconds;

/* json: a dictionary, an array, or NSNull when the answer was empty; nil with an error. The error's code is the HTTP status. */
typedef void (^JellyAnswer)(id json, NSError *error);
- (void)get:(NSString *)path query:(NSDictionary<NSString *, NSString *> *)query then:(JellyAnswer)then;
- (void)send:(NSString *)method path:(NSString *)path query:(NSDictionary<NSString *, NSString *> *)query body:(NSDictionary *)body
    then:(JellyAnswer)then;
- (void)post:(NSString *)path query:(NSDictionary<NSString *, NSString *> *)query body:(NSDictionary *)body then:(JellyAnswer)then;

/* {AccessToken, User: {Id, Name}} is taken in: token and user are set when then gets no error */
- (void)signInAs:(NSString *)name password:(NSString *)password then:(void (^)(NSString *userName, NSError *error))then;
/* the code to type into Jellyfin elsewhere, then the sign-in when that was done. The block returned stops it. */
- (void (^)(void))quickConnect:(void (^)(NSString *code))code then:(void (^)(NSString *userName, NSError *error))then;

- (NSURL *)image:(NSString *)item type:(NSString *)type tag:(NSString *)tag width:(int)width height:(int)height;
/*
 * Where to play an item from: the file itself if tvOS can play it here and it is no taller than height, else a stream
 * the server converts. version (a MediaSourceId), and the indexes of its sound track and subtitles (-1: none): nil for
 * the server's own choice. info: {url, PlaySessionId, MediaSourceId, PlayMethod, streams, sound, subtitles}
 */
- (void)play:(NSDictionary *)item height:(int)height from:(NSString *)version sound:(NSNumber *)sound
    subtitles:(NSNumber *)subtitles then:(void (^)(NSDictionary *info, NSError *error))then;
/* event: @"", @"/Progress", @"/Stopped" */
- (void)report:(NSString *)event item:(NSString *)item info:(NSDictionary *)info at:(double)seconds paused:(BOOL)paused;
@end
