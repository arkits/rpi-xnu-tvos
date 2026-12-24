/* SMB 2 and 3 by libsmb2. Foundation only, so that it can be tested on the Mac (tests/smb-test.m). */
#import <Foundation/Foundation.h>

@interface SMBItem : NSObject
@property (nonatomic, copy) NSString *name;
@property (nonatomic) BOOL folder;
@property (nonatomic) uint64_t size;
@property (nonatomic) NSDate *modified;
@end

@interface SMBLogin : NSObject <NSCopying>
@property (nonatomic, copy) NSString *address;                  /* an address or a name getaddrinfo knows, with :port or not */
@property (nonatomic, copy) NSString *user, *password;          /* no user: as a guest */
@end

extern NSString *const SMBErrorDomain;                          /* the code is an errno; EACCES: the name or password */

/* One connection to one share. Its methods wait for the server: not on the main thread. Any thread, one at a time. */
@interface SMBShare : NSObject
@property (nonatomic, readonly) NSString *name;
- (instancetype)initWithLogin:(SMBLogin *)login share:(NSString *)name;
+ (NSArray<NSString *> *)sharesFor:(SMBLogin *)login error:(NSError **)error;
- (NSArray<SMBItem *> *)list:(NSString *)path error:(NSError **)error;          /* folders first, by name */
- (int64_t)sizeOf:(NSString *)path error:(NSError **)error;                     /* -1: error */
/* Up to length bytes (fewer at the end). The file stays open for the next call. Connects again once if the server is gone. */
- (NSData *)read:(NSString *)path at:(uint64_t)offset length:(size_t)length error:(NSError **)error;
- (void)close;
@end
