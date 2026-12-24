/*
 * The network half of FilesTV, tried on the Mac. files/tests/run.sh builds it; it only reads.
 *   smb-test names                              the parser and the name matching
 *   smb-test find NAME                          an address for a server's name, and every server announced
 *   smb-test ls NAME[:PORT] USER PASSWORD [SHARE [PATH]]     (USER "": as a guest)
 *   smb-test cat NAME[:PORT] USER PASSWORD SHARE PATH        the file to standard output, its speed to standard error
 */
#import "../smb.h"
#import "../find.h"

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		NSMutableArray<NSString *> *a = [NSMutableArray array];
		for (int i = 1; i < argc; i++) {
			[a addObject:@(argv[i])];
		}
		NSString *what = a.count ? a[0] : @"names";
		if ([what isEqualToString:@"names"]) {
			int bad = 0;
#define CHECK(x) do { if (!(x)) { bad++; printf("FAIL: %s\n", #x); } } while (0)
			NSDictionary *d = parse_smb(@" smb://me@Box:1445/My%20Share/x ");
			CHECK([d[@"host"] isEqual:@"box:1445"] && [d[@"user"] isEqual:@"me"] && [d[@"share"] isEqual:@"My Share"]);
			CHECK([parse_smb(@"\\\\box\\pub")[@"share"] isEqual:@"pub"]);
			CHECK([parse_smb(@"box") isEqual:@{@"host": @"box"}]);
			CHECK(parse_smb(@"smb://") == nil);
			CHECK(same_server(@"a-long-server-name", @"A-LONG-SERVER-N-4864"));
			CHECK(same_server(@"box.local", @"BOX") && same_server(@"box", @"box-2") && same_server(@"box", @"Box (2)"));
			CHECK(!same_server(@"boxer", @"box") && !same_server(@"box", @"boxer"));
			printf("%s\n", bad ? "FAIL" : "PASS");
			return bad != 0;
		}
		if ([what isEqualToString:@"find"]) {
			printf("%s\n", find_smb(a[1]).UTF8String ?: "not found");
			for (NSString *s in smb_servers(2)) {
				printf("announced: %s\n", s.UTF8String);
			}
			return 0;
		}
		NSError *e = nil;
		SMBLogin *l = [SMBLogin new];
		l.address = find_smb(a[1]);
		l.user = a[2];
		l.password = a[3];
		if (!l.address) {
			fprintf(stderr, "not found\n");
			return 1;
		}
		if ([what isEqualToString:@"ls"]) {
			NSArray *names = a.count < 5 ? [SMBShare sharesFor:l error:&e] : nil;
			for (NSString *s in names) {
				printf("%s\n", s.UTF8String);
			}
			if (a.count > 4) {
				names = [[[SMBShare alloc] initWithLogin:l share:a[4]] list:a.count > 5 ? a[5] : @"" error:&e];
				for (SMBItem *i in names) {
					printf("%s %12llu %s\n", i.folder ? "d" : "-", i.size, i.name.UTF8String);
				}
			}
			if (!names) {
				fprintf(stderr, "%ld %s\n", (long)e.code, e.localizedDescription.UTF8String);
			}
			return names == nil;
		}
		SMBShare *s = [[SMBShare alloc] initWithLogin:l share:a[4]];
		int64_t size = [s sizeOf:a[5] error:&e];
		NSDate *t = NSDate.date;
		for (uint64_t at = 0; !e && (int64_t)at < size;) {
			@autoreleasepool {
				NSData *d = [s read:a[5] at:at length:512 << 10 error:&e];
				if (!d.length) {
					break;
				}
				fwrite(d.bytes, 1, d.length, stdout);
				at += d.length;
			}
		}
		if (e) {
			fprintf(stderr, "%ld %s\n", (long)e.code, e.localizedDescription.UTF8String);
			return 1;
		}
		fprintf(stderr, "%lld bytes, %.0f MB/s\n", size, (double)size / 1e6 / -t.timeIntervalSinceNow);
		[s close];
	}
	return 0;
}
