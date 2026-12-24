/*
 * The network half of JellyTV, tried on the Mac against a server: jelly-test SERVER USER PASSWORD [HEIGHT]
 * Signs in; prints a Quick Connect code; then each film, episode and track with where it would be played from. Without
 * arguments: the address parser, and the servers that answer on this network.
 */
#import "../api.h"

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		if (argc < 4) {
			int bad = 0;
#define CHECK(text, want) do { NSString *got = [Jellyfin serverFrom:text], *w = want; \
	if (got != w && ![got isEqual:w]) { bad++; printf("FAIL: %s gives %s\n", [text UTF8String], got.UTF8String); } } while (0)
			CHECK(@" box ", @"http://box:8096");
			CHECK(@"192.168.1.20:80", @"http://192.168.1.20:80");
			CHECK(@"https://films.example.org/jelly/", @"https://films.example.org/jelly");
			CHECK(@"http://box", @"http://box");
			CHECK(@"", nil);
			CHECK(@"smb://box", nil);
			printf("%s\n", bad ? "FAIL" : "PASS");
			for (NSDictionary *d in [Jellyfin serversWithin:2]) {
				printf("answers: %s %s\n", [d[@"Name"] UTF8String], [d[@"Address"] UTF8String]);
			}
			return bad != 0;
		}
		Jellyfin *j = [[Jellyfin alloc] initWithServer:[Jellyfin serverFrom:@(argv[1])] device:@"jelly-test"];
		int height = argc > 4 ? atoi(argv[4]) : 480;
		(void)[j quickConnect:^(NSString *code) { printf("code: %s\n", code.UTF8String); } then:^(NSString *n, NSError *e) { (void)n; (void)e; }];
		Jellyfin *k = [[Jellyfin alloc] initWithServer:j.server device:@"jelly-test-2"];
		[k signInAs:@(argv[2]) password:@(argv[3]) then:^(NSString *name, NSError *error) {
			if (error) {
				printf("sign-in: %s\n", error.localizedDescription.UTF8String);
				exit(1);
			}
			printf("signed in: %s\n", name.UTF8String);
			[k get:@"/Items" query:@{@"userId": k.user, @"recursive": @"true", @"includeItemTypes": @"Movie,Episode,Audio"} then:^(id json, NSError *e) {
				__block NSUInteger left = [json[@"Items"] count];
				if (e || !left) {
					exit(1);
				}
				for (NSDictionary *i in json[@"Items"]) {
					[k play:i height:height from:nil sound:nil subtitles:nil then:^(NSDictionary *info, NSError *e2) {
						NSString *what = e2 ? e2.localizedDescription : [[info[@"url"] path] lastPathComponent];
						printf("%s: %s %s\n", [i[@"Name"] UTF8String], [info[@"PlayMethod"] ?: @"error" UTF8String], what.UTF8String);
						if (getenv("URLS")) {
							printf("%s\n", [info[@"url"] absoluteString].UTF8String);
						}
						if (--left == 0) {
							exit(0);
						}
					}];
				}
			}];
		}];
		[NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:30]];
		printf("no answer\n");
		return 1;
	}
}
