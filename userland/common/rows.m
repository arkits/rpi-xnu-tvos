#import "rows.h"
#import "press.h"

@implementation Row
@end

Row *
row(NSString *symbol, NSString *title, NSString *detail, void (^select)(void))
{
	Row *r = [Row new];
	r.symbol = symbol;
	r.title = title;
	r.detail = detail;
	r.select = select;
	return r;
}

@implementation RowsController

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.tableView.rowHeight = 74;
	self.tableView.remembersLastFocusedIndexPath = YES;
	self.tableView.contentInset = UIEdgeInsetsMake(20, 120, 60, 120);
	self.empty = [UILabel new];
	self.empty.textAlignment = NSTextAlignmentCenter;
	self.empty.numberOfLines = 0;
	self.empty.textColor = UIColor.lightGrayColor;
	self.empty.font = [UIFont systemFontOfSize:34];
	self.tableView.backgroundView = self.empty;
}

- (void)note:(NSString *)text { self.empty.text = text; }

/* the first row, until there has been another */
- (NSIndexPath *)indexPathForPreferredFocusedViewInTableView:(UITableView *)t
{
	(void)t;
	return self.sections.count && self.sections[0].count ? [NSIndexPath indexPathForRow:0 inSection:0] : nil;
}

- (Row *)at:(NSIndexPath *)p { return self.sections[(NSUInteger)p.section][(NSUInteger)p.row]; }
- (NSInteger)numberOfSectionsInTableView:(UITableView *)t { (void)t; return (NSInteger)self.sections.count; }
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { (void)t; return (NSInteger)self.sections[(NSUInteger)s].count; }

- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)s
{
	(void)t;
	return (NSUInteger)s < self.headers.count && self.sections[(NSUInteger)s].count ? self.headers[(NSUInteger)s] : nil;
}

- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p
{
	UITableViewCell *c = [t dequeueReusableCellWithIdentifier:@"row"] ?:
	    [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"row"];
	Row *r = [self at:p];
	c.textLabel.text = r.title;
	c.textLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
	c.detailTextLabel.text = r.detail;
	c.detailTextLabel.font = [UIFont monospacedDigitSystemFontOfSize:26 weight:UIFontWeightRegular];
	c.imageView.image = [UIImage systemImageNamed:r.symbol];
	c.imageView.tintColor = self.tint ?: UIColor.systemOrangeColor;
	return c;
}

- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p
{
	[t deselectRowAtIndexPath:p animated:NO];
	[self at:p].select();
}

- (void)pressesBegan:(NSSet<UIPress *> *)presses withEvent:(UIPressesEvent *)event
{
	UITableViewCell *c = (UITableViewCell *)[UIFocusSystem focusSystemForEnvironment:self].focusedItem;
	NSIndexPath *p = [c isKindOfClass:[UITableViewCell class]] ? [self.tableView indexPathForCell:c] : nil;
	Row *r = p ? [self at:p] : nil;
	if (press_type(presses.anyObject) == UIPressTypePlayPause && r.options) {
		r.options();
	} else {
		[super pressesBegan:presses withEvent:event];
	}
}

@end
