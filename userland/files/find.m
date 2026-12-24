#import "find.h"
#include <arpa/inet.h>
#include <dns_sd.h>
#include <netdb.h>
#include <poll.h>

NSDictionary<NSString *, NSString *> *
parse_smb(NSString *text)
{
	NSString *s = [text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
	NSRange scheme = [s rangeOfString:@"://"];
	if (scheme.location != NSNotFound) {
		s = [s substringFromIndex:NSMaxRange(scheme)];
	}
	s = [s stringByReplacingOccurrencesOfString:@"\\" withString:@"/"];
	while ([s hasPrefix:@"/"]) {
		s = [s substringFromIndex:1];
	}
	NSArray<NSString *> *parts = [s componentsSeparatedByString:@"/"];
	NSString *host = parts[0];
	NSMutableDictionary *d = [NSMutableDictionary dictionary];
	NSRange at = [host rangeOfString:@"@" options:NSBackwardsSearch];
	if (at.location != NSNotFound) {
		d[@"user"] = [host substringToIndex:at.location];
		host = [host substringFromIndex:at.location + 1];
	}
	if (!host.length) {
		return nil;
	}
	d[@"host"] = host.lowercaseString;
	if (parts.count > 1 && parts[1].length) {
		d[@"share"] = parts[1].stringByRemovingPercentEncoding ?: parts[1];
	}
	return d;
}

/* answers until the time is up, or *stop */
static void
wait_for(DNSServiceRef ref, double seconds, const BOOL *stop)
{
	NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
	struct pollfd p = {.fd = DNSServiceRefSockFD(ref), .events = POLLIN};
	for (double left; !(stop && *stop) && (left = end.timeIntervalSinceNow) > 0;) {
		if (poll(&p, 1, (int)(left * 1000) + 1) > 0 && DNSServiceProcessResult(ref) != kDNSServiceErr_NoError) {
			break;
		}
	}
}

struct browsing { __unsafe_unretained NSMutableOrderedSet *found; __unsafe_unretained NSString *want; BOOL done; };

static void DNSSD_API
browsed(DNSServiceRef ref, DNSServiceFlags flags, uint32_t interface, DNSServiceErrorType error, const char *name,
    const char *type, const char *domain, void *context)
{
	(void)ref; (void)interface; (void)type; (void)domain;
	struct browsing *b = context;
	NSMutableOrderedSet *found = b->found;
	NSString *s = error == kDNSServiceErr_NoError ? @(name) : nil;
	if (s) {
		if (flags & kDNSServiceFlagsAdd) {
			[found addObject:s];
			b->done = b->want && same_server(b->want, s);
		} else {
			[found removeObject:s];
		}
	}
}

/* want: enough once a server of that name is found */
static NSArray<NSString *> *
browse(double seconds, NSString *want)
{
	NSMutableOrderedSet *found = [NSMutableOrderedSet orderedSet];
	struct browsing b = {found, want, NO};
	DNSServiceRef ref;
	if (DNSServiceBrowse(&ref, 0, 0, "_smb._tcp", "local.", browsed, &b) == kDNSServiceErr_NoError) {
		wait_for(ref, seconds, &b.done);
		DNSServiceRefDeallocate(ref);
	}
	return found.array;
}

NSArray<NSString *> *smb_servers(double seconds) { return browse(seconds, nil); }

struct resolved { char host[1100]; uint16_t port; BOOL done; };

static void DNSSD_API
resolved(DNSServiceRef ref, DNSServiceFlags flags, uint32_t interface, DNSServiceErrorType error, const char *full,
    const char *host, uint16_t port, uint16_t length, const unsigned char *txt, void *context)
{
	(void)ref; (void)flags; (void)interface; (void)full; (void)length; (void)txt;
	struct resolved *r = context;
	if (error == kDNSServiceErr_NoError) {
		strlcpy(r->host, host, sizeof(r->host));
		r->port = ntohs(port);
		r->done = YES;
	}
}

static NSString *
numeric(NSString *host, NSString *port)
{
	struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *list = NULL;
	char text[NI_MAXHOST];
	NSString *v4 = nil, *v6 = nil;
	if (getaddrinfo(host.UTF8String, NULL, &hints, &list) != 0) {
		return nil;
	}
	for (struct addrinfo *a = list; a; a = a->ai_next) {
		if (getnameinfo(a->ai_addr, a->ai_addrlen, text, sizeof(text), NULL, 0, NI_NUMERICHOST) == 0) {
			if (a->ai_family == AF_INET && !v4) {
				v4 = @(text);
			} else if (a->ai_family == AF_INET6 && !v6) {
				v6 = [NSString stringWithFormat:@"[%s]", text];
			}
		}
	}
	freeaddrinfo(list);
	NSString *address = v4 ?: v6;
	return address && port ? [address stringByAppendingFormat:@":%@", port] : address;
}

BOOL
same_server(NSString *asked, NSString *announced)
{
	NSString *a = asked.lowercaseString, *b = announced.lowercaseString;
	if ([a hasSuffix:@".local"]) {
		a = [a substringToIndex:a.length - 6];
	}
	if ([a isEqualToString:b]) {
		return YES;
	}
	NSRange number = [b rangeOfString:@"[- (]+[0-9]+\\)?$" options:NSRegularExpressionSearch];
	if (number.location != NSNotFound) {
		b = [b substringToIndex:number.location];
	}
	/* the same, or cut short: at least as long as a cut NetBIOS name, not just any beginning */
	return [a isEqualToString:b] || (b.length >= 15 && [a hasPrefix:b]);
}

NSString *
find_smb(NSString *host)
{
	NSString *port = nil, *name = host;
	NSRange colon = [host rangeOfString:@":"];
	if (![host hasPrefix:@"["] && colon.location != NSNotFound) {
		port = [host substringFromIndex:colon.location + 1];
		name = [host substringToIndex:colon.location];
	} else if ([host hasPrefix:@"["]) {
		return host;
	}
	BOOL local = [name hasSuffix:@".local"];
	NSString *address = local ? nil : numeric(name, port);
	if (address) {
		return address;
	}
	if (local || ![name containsString:@"."]) {
		for (NSString *s in browse(3, name)) {
			struct resolved r = {0};
			DNSServiceRef ref;
			if (!same_server(name, s) ||
			    DNSServiceResolve(&ref, 0, 0, s.UTF8String, "_smb._tcp", "local.", resolved, &r) != kDNSServiceErr_NoError) {
				continue;
			}
			wait_for(ref, 3, &r.done);
			DNSServiceRefDeallocate(ref);
			if (r.done && (address = numeric(@(r.host), port ?: r.port != 445 ? [NSString stringWithFormat:@"%u", r.port] : nil))) {
				NSLog(@"FilesTV: %@ is %@ by Bonjour", name, s);
				return address;
			}
		}
		address = numeric(local ? name : [name stringByAppendingString:@".local"], port);
	}
	return address;
}
