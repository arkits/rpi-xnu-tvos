/* Finding SMB servers. Foundation only (tested on the Mac by tests/smb-test.m). All of it waits: not on the main thread. */
#import <Foundation/Foundation.h>

/* smb://[user@]name[:port][/share[/...]], or without smb://. nil if there is no name in it. */
NSDictionary<NSString *, NSString *> *parse_smb(NSString *text);        /* host (with :port), and user, share if given */

/* The SMB servers that announce themselves by Bonjour: their names there. */
NSArray<NSString *> *smb_servers(double seconds);

/*
 * An address for a name: as DNS has it, or by Bonjour, or as name.local. A Bonjour name may be the server's cut short
 * (Samba gives its NetBIOS name, 15 letters) and have a number after it. nil: not found.
 */
NSString *find_smb(NSString *host);
BOOL same_server(NSString *asked, NSString *announced);
