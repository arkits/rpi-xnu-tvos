/*
 * HelloTV: the smallest tvOS app, to show that an app of our own builds, installs and runs on rpi-xnu.
 * A title, and a button that counts its presses (the remote's select, or Return on the serial console).
 */
#import <UIKit/UIKit.h>

@interface HelloViewController : UIViewController
@property (nonatomic) UILabel *countLabel;
@property (nonatomic) NSUInteger presses;
@end

@implementation HelloViewController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = [UIColor colorWithRed:0.08 green:0.10 blue:0.22 alpha:1];

	UILabel *title = [UILabel new];
	title.text = @"Hello, world";
	title.font = [UIFont systemFontOfSize:120 weight:UIFontWeightBold];
	title.textColor = UIColor.whiteColor;

	UILabel *subtitle = [UILabel new];
	subtitle.text = @"tvOS on XNU on a Raspberry Pi 4";
	subtitle.font = [UIFont systemFontOfSize:48];
	subtitle.textColor = [UIColor colorWithWhite:1 alpha:0.7];

	UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
	[button setTitle:@"Press me" forState:UIControlStateNormal];
	[button addTarget:self action:@selector(pressed) forControlEvents:UIControlEventPrimaryActionTriggered];

	self.countLabel = [UILabel new];
	self.countLabel.font = [UIFont monospacedDigitSystemFontOfSize:40 weight:UIFontWeightRegular];
	self.countLabel.textColor = [UIColor colorWithWhite:1 alpha:0.7];
	self.countLabel.text = @"Not pressed yet";

	UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[title, subtitle, button, self.countLabel]];
	stack.axis = UILayoutConstraintAxisVertical;
	stack.alignment = UIStackViewAlignmentCenter;
	stack.spacing = 40;
	stack.translatesAutoresizingMaskIntoConstraints = NO;
	[self.view addSubview:stack];
	[NSLayoutConstraint activateConstraints:@[
		[stack.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
		[stack.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
	]];
	NSLog(@"HelloTV: view loaded");
}

- (void)pressed
{
	self.presses++;
	self.countLabel.text = [NSString stringWithFormat:@"Pressed %lu time%s", (unsigned long)self.presses,
	    self.presses == 1 ? "" : "s"];
	NSLog(@"HelloTV: pressed %lu", (unsigned long)self.presses);
}

@end

@interface HelloSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property (nonatomic) UIWindow *window;
@end

@implementation HelloSceneDelegate

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	self.window.rootViewController = [HelloViewController new];
	[self.window makeKeyAndVisible];
	NSLog(@"HelloTV: launched");
}

@end

@interface HelloAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation HelloAppDelegate
@end

int
main(int argc, char *argv[])
{
	@autoreleasepool {
		return UIApplicationMain(argc, argv, nil, NSStringFromClass([HelloAppDelegate class]));
	}
}
