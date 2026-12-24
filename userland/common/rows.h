/* A list with symbols, for FilesTV and JellyTV; rows are titles, details, what Select does and what Play/Pause does. */
#import <UIKit/UIKit.h>

@interface Row : NSObject
@property (nonatomic, copy) NSString *symbol, *title, *detail;
@property (nonatomic, copy) void (^select)(void), (^options)(void);
@end

Row *row(NSString *symbol, NSString *title, NSString *detail, void (^select)(void));

@interface RowsController : UITableViewController
@property (nonatomic) NSArray<NSArray<Row *> *> *sections;      /* then reload the table */
@property (nonatomic) NSArray<NSString *> *headers;
@property (nonatomic) UIColor *tint;                            /* the symbols'; nil: orange */
@property (nonatomic) UILabel *empty;
- (void)note:(NSString *)text;                                  /* in the middle, behind the rows */
@end
