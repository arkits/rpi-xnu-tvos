#import "api.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#define VERSION @"1.0"

@interface Jellyfin ()
@property (nonatomic) NSURLSession *session;
@end

@implementation Jellyfin

- (instancetype)initWithServer:(NSString *)server device:(NSString *)device
{
	if ((self = [super init])) {
		self.server = server;
		self.device = device;
		NSURLSessionConfiguration *c = NSURLSessionConfiguration.ephemeralSessionConfiguration;
		c.timeoutIntervalForRequest = 20;
		self.session = [NSURLSession sessionWithConfiguration:c];
	}
	return self;
}

+ (NSString *)serverFrom:(NSString *)text
{
	NSString *s = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	BOOL bare = [s rangeOfString:@"://"].location == NSNotFound;
	NSURLComponents *u = s.length ? [NSURLComponents componentsWithString:bare ? [@"http://" stringByAppendingString:s] : s] : nil;
	if (!u.host.length || !([u.scheme isEqualToString:@"http"] || [u.scheme isEqualToString:@"https"])) {
		return nil;
	}
	if (bare && !u.port) {
		u.port = @8096;
	}
	u.query = nil;
	u.fragment = nil;
	while ([u.path hasSuffix:@"/"]) {
		u.path = [u.path substringToIndex:u.path.length - 1];
	}
	return u.string;
}

+ (NSArray<NSDictionary *> *)serversWithin:(double)seconds
{
	static const char ask[] = "who is JellyfinServer?";
	NSMutableArray *found = [NSMutableArray array];
	int s = socket(AF_INET, SOCK_DGRAM, 0), on = 1;
	if (s < 0) {
		return found;
	}
	setsockopt(s, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
	struct ifaddrs *list = NULL;
	getifaddrs(&list);
	for (struct ifaddrs *i = list; i; i = i->ifa_next) {
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST) && (i->ifa_flags & IFF_UP) && i->ifa_dstaddr) {
			struct sockaddr_in to = *(struct sockaddr_in *)i->ifa_dstaddr;
			to.sin_port = htons(7359);
			sendto(s, ask, sizeof(ask) - 1, 0, (struct sockaddr *)&to, sizeof(to));
		}
	}
	freeifaddrs(list);
	NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
	for (double left; (left = end.timeIntervalSinceNow) > 0;) {
		struct pollfd p = {.fd = s, .events = POLLIN};
		char b[4096];
		ssize_t n = poll(&p, 1, (int)(left * 1000) + 1) > 0 ? recv(s, b, sizeof(b), 0) : 0;
		NSDictionary *d = n > 0 ? [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:b length:(size_t)n] options:0 error:nil] : nil;
		if ([d isKindOfClass:[NSDictionary class]] && [d[@"Address"] isKindOfClass:[NSString class]] && ![found containsObject:d]) {
			[found addObject:d];
		}
	}
	close(s);
	return found;
}

static NSString *
quoted(NSString *s)
{
	NSCharacterSet *ok = [NSCharacterSet characterSetWithCharactersInString:
	    @"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"];
	return [s stringByAddingPercentEncodingWithAllowedCharacters:ok] ?: @"";
}

- (NSURL *)url:(NSString *)path query:(NSDictionary<NSString *, NSString *> *)query
{
	NSMutableString *s = [NSMutableString stringWithFormat:@"%@%@", self.server, path];
	NSString *sep = [path containsString:@"?"] ? @"&" : @"?";
	for (NSString *k in [query.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
		[s appendFormat:@"%@%@=%@", sep, k, quoted(query[k])];
		sep = @"&";
	}
	return [NSURL URLWithString:s];
}

- (void)send:(NSString *)method path:(NSString *)path query:(NSDictionary *)query body:(NSDictionary *)body then:(JellyAnswer)then
{
	NSMutableURLRequest *r = [NSMutableURLRequest requestWithURL:[self url:path query:query]];
	r.HTTPMethod = method;
	[r setValue:[NSString stringWithFormat:@"MediaBrowser Client=\"JellyTV\", Device=\"Raspberry%%20Pi%%20tvOS\", DeviceId=\"%@\", Version=\"%@\"%@",
	    self.device, VERSION, self.token ? [NSString stringWithFormat:@", Token=\"%@\"", self.token] : @""] forHTTPHeaderField:@"Authorization"];
	[r setValue:@"application/json" forHTTPHeaderField:@"Accept"];
	if (body) {
		r.HTTPBody = [NSJSONSerialization dataWithJSONObject:body options:0 error:nil];
		[r setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
	}
	[[self.session dataTaskWithRequest:r completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
		NSInteger status = [response isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse *)response).statusCode : 0;
		id json = nil;
		if (!error && (status < 200 || status > 299)) {
			NSString *why = status == 401 ? @"The server refused: wrong name or password, or signed out." :
			    [NSString stringWithFormat:@"The server answered %ld.", (long)status];
			error = [NSError errorWithDomain:@"Jellyfin" code:status userInfo:@{NSLocalizedDescriptionKey: why}];
		} else if (!error) {
			json = data.length ? [NSJSONSerialization JSONObjectWithData:data options:NSJSONReadingAllowFragments error:&error] : NSNull.null;
			if (!json) {
				error = [NSError errorWithDomain:@"Jellyfin" code:0 userInfo:@{NSLocalizedDescriptionKey:
				    @"Something answers at this address, but it isn't Jellyfin."}];
			}
		}
		if (error) {
			NSLog(@"JellyTV: %@ %@: %@", method, path, error.localizedDescription);
		}
		dispatch_async(dispatch_get_main_queue(), ^{ then(json, error); });
	}] resume];
}

- (void)get:(NSString *)path query:(NSDictionary *)query then:(JellyAnswer)then
{
	[self send:@"GET" path:path query:query body:nil then:then];
}

- (void)post:(NSString *)path query:(NSDictionary *)query body:(NSDictionary *)body then:(JellyAnswer)then
{
	[self send:@"POST" path:path query:query body:body then:then];
}

- (void)take:(id)json error:(NSError *)error then:(void (^)(NSString *, NSError *))then
{
	NSString *token = error ? nil : json[@"AccessToken"], *user = error ? nil : json[@"User"][@"Id"];
	if (!token || !user) {
		then(nil, error ?: [NSError errorWithDomain:@"Jellyfin" code:0 userInfo:@{NSLocalizedDescriptionKey: @"The server gave no sign-in."}]);
		return;
	}
	self.token = token;
	self.user = user;
	then(json[@"User"][@"Name"] ?: @"", nil);
}

- (void)signInAs:(NSString *)name password:(NSString *)password then:(void (^)(NSString *, NSError *))then
{
	[self post:@"/Users/AuthenticateByName" query:nil body:@{@"Username": name, @"Pw": password} then:^(id json, NSError *error) {
		[self take:json error:error then:then];
	}];
}

- (void (^)(void))quickConnect:(void (^)(NSString *))code then:(void (^)(NSString *, NSError *))then
{
	__block BOOL stop = NO;
	[self post:@"/QuickConnect/Initiate" query:nil body:nil then:^(id json, NSError *error) {
		NSString *secret = error ? nil : json[@"Secret"];
		if (stop) {
			return;
		}
		if (!secret) {
			then(nil, error.code == 401 ? [NSError errorWithDomain:@"Jellyfin" code:401 userInfo:@{NSLocalizedDescriptionKey:
			    @"Quick Connect is off on this server."}] : error);
			return;
		}
		code(json[@"Code"]);
		[NSTimer scheduledTimerWithTimeInterval:3 repeats:YES block:^(NSTimer *t) {
			if (stop) {
				[t invalidate];
				return;
			}
			[self get:@"/QuickConnect/Connect" query:@{@"secret": secret} then:^(id state, NSError *e) {
				if (stop || (!e && ![state[@"Authenticated"] boolValue]) || (e && e.code != 404)) {
					return;                 /* not yet; or the network, which may come back */
				}
				stop = YES;
				[t invalidate];
				if (e) {
					then(nil, [NSError errorWithDomain:@"Jellyfin" code:404 userInfo:@{NSLocalizedDescriptionKey: @"The code has run out."}]);
					return;
				}
				[self post:@"/Users/AuthenticateWithQuickConnect" query:nil body:@{@"Secret": secret} then:^(id j, NSError *e2) {
					[self take:j error:e2 then:then];
				}];
			}];
		}];
	}];
	return ^{ stop = YES; };
}

- (NSURL *)image:(NSString *)item type:(NSString *)type tag:(NSString *)tag width:(int)width height:(int)height
{
	return [self url:[NSString stringWithFormat:@"/Items/%@/Images/%@", item, type] query:@{@"tag": tag ?: @"", @"quality": @"85",
	    @"format": @"Jpg", @"fillWidth": @(width).stringValue, @"fillHeight": @(height).stringValue}];
}

/*
 * What tvOS plays on this port: HEVC of 8 and 10 bits, on the Pi 4's own decoder, and H.264 of 8 bits, by Apple's software
 * decoder. VP9 and AV1 have none. HDR is the server's to turn into SDR: the screen here is SDR, and nothing on the way does it.
 */
static NSDictionary *
profile(int height, int bitrate)
{
	NSString *h = @(height).stringValue, *w = @(height * 16 / 9 + 2).stringValue;
	NSDictionary *(^most)(NSString *, NSString *) = ^(NSString *what, NSString *value) {
		return @{@"Condition": @"LessThanEqual", @"Property": what, @"Value": value, @"IsRequired": @NO};
	};
	return @{
		@"Name": @"JellyTV",
		@"MaxStreamingBitrate": @(bitrate), @"MaxStaticBitrate": @(bitrate), @"MusicStreamingTranscodingBitrate": @192000,
		@"DirectPlayProfiles": @[
			@{@"Type": @"Video", @"Container": @"mp4,m4v,mov", @"VideoCodec": @"hevc,h264", @"AudioCodec": @"aac,mp3"},
			@{@"Type": @"Audio", @"Container": @"mp3"},
			@{@"Type": @"Audio", @"Container": @"m4a,mp4", @"AudioCodec": @"aac,alac"},
			@{@"Type": @"Audio", @"Container": @"flac"}],
		@"TranscodingProfiles": @[
			@{@"Type": @"Video", @"Context": @"Streaming", @"Protocol": @"hls", @"Container": @"ts", @"VideoCodec": @"h264",
			  @"AudioCodec": @"aac", @"MaxAudioChannels": @"2", @"MinSegments": @2, @"BreakOnNonKeyFrames": @YES,
			  @"EnableSubtitlesInManifest": @YES},
			/* HEVC as it is, out of any file: in pieces of mp4, the only ones tvOS takes it in. What has to be converted is H.264 */
			@{@"Type": @"Video", @"Context": @"Streaming", @"Protocol": @"hls", @"Container": @"mp4", @"VideoCodec": @"h264,hevc",
			  @"AudioCodec": @"aac", @"MaxAudioChannels": @"2", @"MinSegments": @2, @"BreakOnNonKeyFrames": @YES,
			  @"EnableSubtitlesInManifest": @YES},
			@{@"Type": @"Audio", @"Context": @"Streaming", @"Protocol": @"http", @"Container": @"mp3", @"AudioCodec": @"mp3",
			  @"MaxAudioChannels": @"2"}],
		@"CodecProfiles": @[
			@{@"Type": @"Video", @"Codec": @"h264", @"Conditions": @[
				most(@"Height", h), most(@"Width", w), most(@"VideoLevel", @"42"), most(@"VideoBitDepth", @"8"),
				@{@"Condition": @"EqualsAny", @"Property": @"VideoProfile", @"Value": @"high|main|baseline|constrained baseline",
				  @"IsRequired": @NO}]},
			@{@"Type": @"Video", @"Codec": @"hevc", @"Conditions": @[
				most(@"Height", h), most(@"Width", w), most(@"VideoLevel", @"153"), most(@"VideoBitDepth", @"10"),
				@{@"Condition": @"EqualsAny", @"Property": @"VideoProfile", @"Value": @"main|main 10", @"IsRequired": @NO},
				@{@"Condition": @"EqualsAny", @"Property": @"VideoRangeType", @"Value": @"SDR", @"IsRequired": @NO},
				/* (tvOS plays a file only if its parameter sets are at its beginning) */
				@{@"Condition": @"EqualsAny", @"Property": @"VideoCodecTag", @"Value": @"hvc1", @"IsRequired": @NO}]},
			@{@"Type": @"VideoAudio", @"Conditions": @[most(@"AudioChannels", @"2"),
				/* the player takes a file's first sound track: for another the server has to make a stream */
				@{@"Condition": @"Equals", @"Property": @"IsSecondaryAudio", @"Value": @"false", @"IsRequired": @NO}]}],
		@"SubtitleProfiles": @[
			@{@"Format": @"vtt", @"Method": @"Hls"},
			@{@"Format": @"pgssub", @"Method": @"Encode"}, @{@"Format": @"dvdsub", @"Method": @"Encode"},
			@{@"Format": @"dvbsub", @"Method": @"Encode"}],
	};
}

- (void)play:(NSDictionary *)item height:(int)height from:(NSString *)version sound:(NSNumber *)sound subtitles:(NSNumber *)subtitles then:(void (^)(NSDictionary *, NSError *))then
{
	NSString *iid = item[@"Id"];
	BOOL audio = [item[@"MediaType"] isEqual:@"Audio"];
	int bitrate = height <= 360 ? 1500000 : height <= 480 ? 2500000 : height <= 720 ? 5000000 : 10000000;
	NSMutableDictionary *ask = [@{
		@"UserId": self.user, @"MaxStreamingBitrate": @(bitrate), @"DeviceProfile": profile(height, bitrate),
		@"EnableDirectPlay": @YES, @"EnableDirectStream": @YES, @"EnableTranscoding": @YES,
		@"AllowVideoStreamCopy": @YES, @"AllowAudioStreamCopy": @YES,
	} mutableCopy];
	/* the server takes the tracks only along with the version they are of */
	ask[@"MediaSourceId"] = version;
	ask[@"AudioStreamIndex"] = version ? sound : nil;
	ask[@"SubtitleStreamIndex"] = version ? subtitles : nil;
	[self post:[NSString stringWithFormat:@"/Items/%@/PlaybackInfo", iid] query:@{@"userId": self.user} body:ask
	    then:^(id json, NSError *error) {
		NSDictionary *source = error ? nil : [json[@"MediaSources"] firstObject];
		if (!source) {
			NSString *code = error ? nil : json[@"ErrorCode"];
			then(nil, error ?: [NSError errorWithDomain:@"Jellyfin" code:0 userInfo:@{NSLocalizedDescriptionKey:
			    [NSString stringWithFormat:@"The server has nothing to play here%@%@.", code ? @": " : @"", code ?: @""]}]);
			return;
		}
		NSString *session = json[@"PlaySessionId"] ?: @"", *sid = source[@"Id"] ?: iid, *convert = source[@"TranscodingUrl"];
		NSURL *url;
		if ([source[@"SupportsDirectPlay"] boolValue]) {
			/* the name's ending is what AVFoundation goes by */
			NSString *ext = [[source[@"Container"] componentsSeparatedByString:@","] firstObject] ?: (audio ? @"mp3" : @"mp4");
			if ([source[@"Path"] pathExtension].length) {
				ext = [source[@"Path"] pathExtension].lowercaseString;
			}
			url = [self url:[NSString stringWithFormat:@"/%@/%@/stream.%@", audio ? @"Audio" : @"Videos", iid, ext] query:@{
			    @"static": @"true", @"mediaSourceId": sid, @"playSessionId": session, @"deviceId": self.device, @"ApiKey": self.token}];
		} else if (convert.length) {
			url = [NSURL URLWithString:[self.server stringByAppendingString:convert]];
		}
		if (!url) {
			then(nil, [NSError errorWithDomain:@"Jellyfin" code:0 userInfo:@{NSLocalizedDescriptionKey:
			    @"The server can't convert this into something that plays here."}]);
			return;
		}
		NSString *how = [source[@"SupportsDirectPlay"] boolValue] ? @"DirectPlay" : @"Transcode";
		NSLog(@"JellyTV: %@ %@", how, url.path);
		NSNumber *(^of)(NSNumber *, NSString *) = ^(NSNumber *mine, NSString *key) {
			return mine ?: ([source[key] isKindOfClass:[NSNumber class]] ? source[key] : @-1);
		};
		then(@{@"url": url, @"PlaySessionId": session, @"MediaSourceId": sid, @"PlayMethod": how,
		    @"streams": [source[@"MediaStreams"] isKindOfClass:[NSArray class]] ? source[@"MediaStreams"] : @[],
		    @"sound": of(sound, @"DefaultAudioStreamIndex"), @"subtitles": of(subtitles, @"DefaultSubtitleStreamIndex")}, nil);
	}];
}

- (void)report:(NSString *)event item:(NSString *)item info:(NSDictionary *)info at:(double)seconds paused:(BOOL)paused
{
	[self post:[@"/Sessions/Playing" stringByAppendingString:event] query:nil body:@{
		@"ItemId": item, @"MediaSourceId": info[@"MediaSourceId"], @"PlaySessionId": info[@"PlaySessionId"],
		@"AudioStreamIndex": info[@"sound"], @"SubtitleStreamIndex": info[@"subtitles"],
		@"PlayMethod": info[@"PlayMethod"], @"PositionTicks": @((long long)(seconds * 1e7)), @"IsPaused": @(paused), @"CanSeek": @YES,
	} then:^(id json, NSError *error) { (void)json; (void)error; }];
}

@end
