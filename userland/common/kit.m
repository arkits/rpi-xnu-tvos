#import "kit.h"
#import "press.h"
#import <Security/Security.h>

@implementation PressView

- (BOOL)canBecomeFocused
{
	return YES;
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	NSMutableSet *rest = [NSMutableSet set];
	for (UIPress *p in presses) {
		/* Menu acts when it is let go: acting earlier would leave the release to the screen below, which would close too */
		if (press_type(p) != UIPressTypeMenu && !(self.pressed && self.pressed(press_type(p)))) {
			[rest addObject:p];
		}
	}
	if (rest.count) {
		[super pressesBegan:rest withEvent:event];
	}
}

- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	NSMutableSet *rest = [presses mutableCopy];
	for (UIPress *p in presses) {
		if (press_type(p) == UIPressTypeMenu && self.pressed && self.pressed(UIPressTypeMenu)) {
			[rest removeObject:p];
		}
	}
	if (rest.count) {
		[super pressesEnded:rest withEvent:event];
	}
}

@end

/* The keyboard */

@interface KeyButton : UIButton
+ (instancetype)titled:(NSString *)title;
@end

@implementation KeyButton

+ (instancetype)titled:(NSString *)title
{
	KeyButton *b = [KeyButton buttonWithType:UIButtonTypeCustom];
	b.layer.cornerRadius = 10;
	b.backgroundColor = [UIColor colorWithWhite:1 alpha:0.12];
	b.titleLabel.font = [UIFont systemFontOfSize:34 weight:UIFontWeightMedium];
	[b setTitle:title forState:UIControlStateNormal];
	[b setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
	[b setTitleColor:UIColor.blackColor forState:UIControlStateFocused];
	return b;
}

- (CGSize)intrinsicContentSize { return CGSizeMake(ceil(self.titleLabel.intrinsicContentSize.width) + 80, 72); }

- (void)didUpdateFocusInContext:(UIFocusUpdateContext *)context withAnimationCoordinator:(UIFocusAnimationCoordinator *)coordinator
{
	[super didUpdateFocusInContext:context withAnimationCoordinator:coordinator];
	self.backgroundColor = self.focused ? UIColor.whiteColor : [UIColor colorWithWhite:1 alpha:0.12];
}

@end

#define COLUMNS 10
static NSString *const key_pages[] = {
	@"1234567890qwertyuiopasdfghjkl-zxcvbnm._/",
	@"1234567890QWERTYUIOPASDFGHJKL-ZXCVBNM._/",
	@"1234567890!@#$%^&*()+=[]{}<>|~:;'\",?\\`\u00a3\u20ac",
};

@interface KeyboardController ()
@property (nonatomic, copy) void (^done)(NSString *);
@property (nonatomic) NSMutableString *text;
@property (nonatomic) BOOL secure, reveal;
@property (nonatomic) BOOL typing;      /* the last key was a real keyboard's letter: Return is Done, not the key in focus */
@property (nonatomic) UILabel *shown;
@property (nonatomic) NSMutableArray<UIButton *> *keys;
@property (nonatomic) UIButton *shift, *symbols, *show;
@property (nonatomic) int page;
@end

@implementation KeyboardController

+ (void)askFrom:(UIViewController *)from title:(NSString *)title text:(NSString *)text secure:(BOOL)secure
    done:(void (^)(NSString *))done
{
	KeyboardController *k = [KeyboardController new];
	k.title = title;
	k.text = [text ?: @"" mutableCopy];
	k.secure = secure;
	k.done = done;
	k.modalPresentationStyle = UIModalPresentationFullScreen;
	[from presentViewController:k animated:NO completion:nil];
}

- (UIButton *)key:(NSString *)title frame:(CGRect)frame action:(SEL)action
{
	KeyButton *b = [KeyButton titled:title];
	b.frame = frame;
	[b addTarget:self action:action forControlEvents:UIControlEventPrimaryActionTriggered];
	[self.view addSubview:b];
	return b;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = [UIColor colorWithRed:0.05 green:0.06 blue:0.09 alpha:1];
	CGFloat w = 120, h = 90, gap = 14, left = (1920 - COLUMNS * w - (COLUMNS - 1) * gap) / 2, top = 400;

	UILabel *title = [[UILabel alloc] initWithFrame:CGRectMake(left, 110, 1920 - 2 * left, 60)];
	title.font = [UIFont systemFontOfSize:40 weight:UIFontWeightSemibold];
	title.textColor = UIColor.lightGrayColor;
	title.text = self.title;
	[self.view addSubview:title];
	self.shown = [[UILabel alloc] initWithFrame:CGRectMake(left, 210, 1920 - 2 * left, 100)];
	self.shown.font = [UIFont monospacedSystemFontOfSize:48 weight:UIFontWeightRegular];
	self.shown.lineBreakMode = NSLineBreakByTruncatingHead;
	self.shown.textColor = UIColor.whiteColor;
	[self.view addSubview:self.shown];

	self.keys = [NSMutableArray array];
	for (int i = 0; i < 4 * COLUMNS; i++) {
		[self.keys addObject:[self key:@"" frame:CGRectMake(left + (i % COLUMNS) * (w + gap), top + (i / COLUMNS) * (h + gap), w, h)
		    action:@selector(typed:)]];
	}
	CGFloat y = top + 4 * (h + gap), two = 2 * w + gap;
	self.shift = [self key:@"ABC" frame:CGRectMake(left, y, w, h) action:@selector(shifted)];
	self.symbols = [self key:@"#+=" frame:CGRectMake(left + w + gap, y, w, h) action:@selector(symbol)];
	[self key:@"space" frame:CGRectMake(left + 2 * (w + gap), y, two, h) action:@selector(space)];
	[self key:@"delete" frame:CGRectMake(left + 4 * (w + gap), y, two, h) action:@selector(rub)];
	self.show = [self key:self.secure ? @"show" : @"clear" frame:CGRectMake(left + 6 * (w + gap), y, two, h)
	    action:self.secure ? @selector(peek) : @selector(clear)];
	[self key:@"Done" frame:CGRectMake(left + 8 * (w + gap), y, two, h) action:@selector(finish)];
	[self setPage:0];
	[self update];
}

- (void)setPage:(int)page
{
	_page = page;
	for (NSUInteger i = 0; i < self.keys.count; i++) {
		[self.keys[i] setTitle:[key_pages[page] substringWithRange:NSMakeRange(i, 1)] forState:UIControlStateNormal];
	}
	[self.shift setTitle:page == 1 ? @"abc" : @"ABC" forState:UIControlStateNormal];
	[self.symbols setTitle:page == 2 ? @"abc" : @"#+=" forState:UIControlStateNormal];
}

- (void)update
{
	NSString *s = self.text;
	if (self.secure && !self.reveal) {
		s = [@"" stringByPaddingToLength:s.length withString:@"\u2022" startingAtIndex:0];
	}
	self.shown.text = [s stringByAppendingString:@"\u2502"];
}

- (void)typed:(UIButton *)b { [self.text appendString:[b titleForState:UIControlStateNormal]]; [self update]; }
- (void)space { [self.text appendString:@" "]; [self update]; }
- (void)clear { [self.text setString:@""]; [self update]; }
- (void)shifted { self.page = self.page == 1 ? 0 : 1; }
- (void)symbol { self.page = self.page == 2 ? 0 : 2; }

- (void)peek
{
	self.reveal = !self.reveal;
	[self.show setTitle:self.reveal ? @"hide" : @"show" forState:UIControlStateNormal];
	[self update];
}

- (void)rub
{
	if (self.text.length) {
		[self.text deleteCharactersInRange:[self.text rangeOfComposedCharacterSequenceAtIndex:self.text.length - 1]];
	}
	[self update];
}

- (void)close:(NSString *)text
{
	void (^done)(NSString *) = self.done;
	self.done = nil;
	[self dismissViewControllerAnimated:NO completion:^{ if (done) done(text); }];
}

- (void)finish { [self close:self.text]; }

/* A real keyboard: its letters are typed, Backspace deletes, and Return after them is Done. */
- (BOOL)keyed:(UIPress *)press
{
	UIKeyboardHIDUsage code = press.key.keyCode;
	NSString *s = press.key.characters;
	if (!press.key || (press.key.modifierFlags & (UIKeyModifierCommand | UIKeyModifierControl))) {
		return NO;
	}
	if (code == UIKeyboardHIDUsageKeyboardDeleteOrBackspace) {
		[self rub];
	} else if (code == UIKeyboardHIDUsageKeyboardReturnOrEnter) {
		if (self.typing) {
			[self finish];
		}
		return self.typing;
	} else if (((code >= UIKeyboardHIDUsageKeyboardA && code <= UIKeyboardHIDUsageKeyboard0) ||
	    (code >= UIKeyboardHIDUsageKeyboardSpacebar && code <= UIKeyboardHIDUsageKeyboardSlash) ||
	    (code >= UIKeyboardHIDUsageKeypadSlash && code <= UIKeyboardHIDUsageKeypadPeriod)) && s.length &&
	    [s characterAtIndex:0] >= ' ') {
		[self.text appendString:s];
		[self update];
	} else {
		self.typing = NO;
		return NO;
	}
	self.typing = YES;
	return YES;
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	if (press_type(presses.anyObject) != UIPressTypeMenu && ![self keyed:presses.anyObject]) {
		[super pressesBegan:presses withEvent:event];
	}
}

- (void)pressesEnded:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	if (press_type(presses.anyObject) == UIPressTypeMenu) {
		[self close:nil];
	} else {
		[super pressesEnded:presses withEvent:event];
	}
}

@end

/* The form */

@implementation FormField

+ (instancetype)key:(NSString *)key title:(NSString *)title value:(NSString *)value placeholder:(NSString *)placeholder
    secure:(BOOL)secure
{
	FormField *f = [FormField new];
	f.key = key;
	f.title = title;
	f.value = value ?: @"";
	f.placeholder = placeholder;
	f.secure = secure;
	return f;
}

@end

@interface FormController ()
@property (nonatomic) NSArray<FormField *> *fields;
@property (nonatomic) NSMutableArray *buttons, *actions;
@property (nonatomic) BOOL busy;
@end

@implementation FormController

- (instancetype)initWithTitle:(NSString *)title fields:(NSArray<FormField *> *)fields
{
	if ((self = [super initWithStyle:UITableViewStyleGrouped])) {
		self.title = title;
		self.fields = fields;
		self.buttons = [NSMutableArray array];
		self.actions = [NSMutableArray array];
	}
	return self;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.tableView.contentInset = UIEdgeInsetsMake(0, 300, 0, 300);
	self.tableView.remembersLastFocusedIndexPath = YES;
}

- (void)addButton:(NSString *)title action:(void (^)(FormController *, NSDictionary<NSString *, NSString *> *))action
{
	[self.buttons addObject:title];
	[self.actions addObject:[action copy]];
}

- (void)say:(NSString *)note busy:(BOOL)busy
{
	self.note = note;
	self.busy = busy;
	[UIView performWithoutAnimation:^{
		[self.tableView beginUpdates];
		UITableViewHeaderFooterView *v = [self.tableView footerViewForSection:1];
		v.textLabel.text = note;
		[v setNeedsLayout];
		[self.tableView endUpdates];
	}];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)t { (void)t; return 2; }

- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)section
{
	(void)t;
	return (NSInteger)(section ? self.buttons.count : self.fields.count);
}

- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)section
{
	(void)t;
	return section ? self.note ?: @" " : nil;
}

- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)path
{
	NSString *kind = path.section ? @"button" : @"field";
	UITableViewCell *c = [t dequeueReusableCellWithIdentifier:kind] ?:
	    [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:kind];
	if (path.section) {
		c.textLabel.text = self.buttons[(NSUInteger)path.row];
	} else {
		[self show:self.fields[(NSUInteger)path.row] in:c];
	}
	return c;
}

- (void)show:(FormField *)f in:(UITableViewCell *)c
{
	c.textLabel.text = f.title;
	c.detailTextLabel.text = !f.value.length ? f.placeholder : !f.secure ? f.value :
	    [@"" stringByPaddingToLength:f.value.length withString:@"\u2022" startingAtIndex:0];
}

- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)path
{
	[t deselectRowAtIndexPath:path animated:NO];
	if (self.busy) {
		return;
	}
	if (path.section) {
		NSMutableDictionary *values = [NSMutableDictionary dictionary];
		for (FormField *f in self.fields) {
			values[f.key] = f.value;
		}
		((void (^)(FormController *, NSDictionary *))self.actions[(NSUInteger)path.row])(self, values);
		return;
	}
	FormField *f = self.fields[(NSUInteger)path.row];
	[KeyboardController askFrom:self title:f.title text:f.secure ? @"" : f.value secure:f.secure done:^(NSString *text) {
		if (text) {
			f.value = text;
			[self show:f in:[t cellForRowAtIndexPath:path]];        /* (a reload would send the focus to the top) */
		}
	}];
}

@end

/* Secrets */

static NSMutableDictionary *
secret_query(NSString *name)
{
	return [@{(id)kSecClass: (id)kSecClassGenericPassword, (id)kSecAttrService: NSBundle.mainBundle.bundleIdentifier,
	    (id)kSecAttrAccount: name} mutableCopy];
}

NSString *
secret_get(NSString *name)
{
	NSMutableDictionary *q = secret_query(name);
	q[(id)kSecReturnData] = @YES;
	CFTypeRef found = NULL;
	if (SecItemCopyMatching((CFDictionaryRef)q, &found) == errSecSuccess && found) {
		return [[NSString alloc] initWithData:(__bridge_transfer NSData *)found encoding:NSUTF8StringEncoding];
	}
	return [NSUserDefaults.standardUserDefaults stringForKey:[@"secret." stringByAppendingString:name]];
}

void
secret_set(NSString *name, NSString *value)
{
	NSString *plain = [@"secret." stringByAppendingString:name];
	SecItemDelete((CFDictionaryRef)secret_query(name));
	[NSUserDefaults.standardUserDefaults removeObjectForKey:plain];
	if (!value) {
		return;
	}
	NSMutableDictionary *q = secret_query(name);
	q[(id)kSecValueData] = [value dataUsingEncoding:NSUTF8StringEncoding];
	q[(id)kSecAttrAccessible] = (id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
	OSStatus e = SecItemAdd((CFDictionaryRef)q, NULL);
	if (e != errSecSuccess) {
		NSLog(@"%@: the keychain refuses (%d): kept in the preferences", NSProcessInfo.processInfo.processName, (int)e);
		[NSUserDefaults.standardUserDefaults setObject:value forKey:plain];
	}
}

void
say(UIViewController *from, NSString *title, NSString *text)
{
	UIAlertController *a = [UIAlertController alertControllerWithTitle:title message:text preferredStyle:UIAlertControllerStyleAlert];
	[a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
	[from presentViewController:a animated:NO completion:nil];
}

void
choose(UIViewController *from, NSString *title, NSArray<NSString *> *choices, void (^chosen)(NSUInteger))
{
	UIAlertController *a = [UIAlertController alertControllerWithTitle:title message:nil preferredStyle:UIAlertControllerStyleAlert];
	[choices enumerateObjectsUsingBlock:^(NSString *s, NSUInteger i, BOOL *stop) {
		(void)stop;
		[a addAction:[UIAlertAction actionWithTitle:s style:UIAlertActionStyleDefault handler:^(UIAlertAction *x) {
			(void)x;
			chosen(i);
		}]];
	}];
	[a addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
	[from presentViewController:a animated:NO completion:nil];
}

UIButton *
plain_button(NSString *title, void (^act)(void))
{
	KeyButton *b = [KeyButton titled:title];
	[b addAction:[UIAction actionWithHandler:^(UIAction *a) { (void)a; act(); }] forControlEvents:UIControlEventPrimaryActionTriggered];
	b.frame = (CGRect){CGPointZero, b.intrinsicContentSize};        /* a navigation bar goes by the frame */
	return b;
}

UIWindow *
app_window(UIScene *scene, UIViewController *root)
{
	UIWindow *w = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	w.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
	w.backgroundColor = [UIColor colorWithRed:0.05 green:0.06 blue:0.09 alpha:1];
	UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:root];
	/* solid: rows would show through the title. (tvOS has no UINavigationBarAppearance: it ends the app.) */
	UIImage *solid = [[[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(8, 8)] imageWithActions:^(UIGraphicsImageRendererContext *c) {
		[w.backgroundColor setFill];
		[c fillRect:CGRectMake(0, 0, 8, 8)];
	}];
	[nav.navigationBar setBackgroundImage:[solid resizableImageWithCapInsets:UIEdgeInsetsZero] forBarMetrics:UIBarMetricsDefault];
	nav.navigationBar.shadowImage = [UIImage new];
	nav.navigationBar.titleTextAttributes = @{NSForegroundColorAttributeName: UIColor.whiteColor};
	w.rootViewController = nav;
	[w makeKeyAndVisible];
	return w;
}
