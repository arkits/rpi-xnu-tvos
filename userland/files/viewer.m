#import "viewer.h"
#import "../common/kit.h"
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#define BIGGEST (128ull << 20)          /* read whole into memory at most: pictures, PDFs */
#define MOST_TEXT (1u << 20)

FileKind
file_kind(NSString *name)
{
	static NSDictionary *kinds;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		NSMutableDictionary *d = [NSMutableDictionary dictionary];
		NSDictionary *lists = @{
			@(FileImage): @"jpg jpeg png gif webp bmp tif tiff heic heif ico",
			@(FileVideo): @"mp4 m4v mov",
			@(FileAudio): @"mp3 m4a aac wav aif aiff flac caf",
			@(FileText): @"txt md log csv json xml html css yml yaml ini conf cfg toml srt vtt nfo py c h cpp m sh js ts rs go java",
			@(FilePDF): @"pdf",
			@(FileNoDecoder): @"webm mkv avi wmv flv ogg ogv opus wma mpg mpeg ts vob",
		};
		for (NSNumber *k in lists) {
			for (NSString *e in [lists[k] componentsSeparatedByString:@" "]) {
				d[e] = k;
			}
		}
		kinds = d;
	});
	return [kinds[name.pathExtension.lowercaseString] intValue];
}

NSString *
file_size(uint64_t bytes)
{
	return [NSByteCountFormatter stringFromByteCount:(long long)bytes countStyle:NSByteCountFormatterCountStyleFile];
}

static NSData *
read_whole(SMBShare *share, NSString *path, uint64_t most, BOOL cut, NSError **error)
{
	int64_t size = [share sizeOf:path error:error];
	if (size < 0) {
		return nil;
	}
	if ((uint64_t)size > most && !cut) {
		*error = [NSError errorWithDomain:SMBErrorDomain code:EFBIG userInfo:@{NSLocalizedDescriptionKey:
		    [NSString stringWithFormat:@"It is too large to open here (%@).", file_size((uint64_t)size)]}];
		return nil;
	}
	return [share read:path at:0 length:(size_t)MIN((uint64_t)size, most) error:error];
}

static UILabel *
bottom_label(UIView *v)
{
	UILabel *l = [[UILabel alloc] initWithFrame:CGRectMake(0, 1020, 1920, 60)];
	l.textAlignment = NSTextAlignmentCenter;
	l.font = [UIFont systemFontOfSize:26];
	l.textColor = UIColor.whiteColor;
	l.backgroundColor = [UIColor colorWithWhite:0 alpha:0.5];
	[v addSubview:l];
	return l;
}

/* Pictures */

@interface PictureController ()
@property (nonatomic) SMBShare *share;
@property (nonatomic) NSArray<NSString *> *paths;
@property (nonatomic) NSUInteger index;
@property (nonatomic) UIImageView *picture;
@property (nonatomic) UILabel *label;
@property (nonatomic) NSCache<NSNumber *, UIImage *> *ready;
@property (nonatomic) dispatch_queue_t queue;
@property (nonatomic) NSTimer *show;
@end

@implementation PictureController

- (instancetype)initWithLogin:(SMBLogin *)login share:(NSString *)share paths:(NSArray<NSString *> *)paths at:(NSUInteger)index
{
	if ((self = [super init])) {
		self.share = [[SMBShare alloc] initWithLogin:login share:share];
		self.paths = paths;
		self.index = index;
		self.ready = [NSCache new];
		self.ready.countLimit = 3;                      /* 8 MB each */
		self.queue = dispatch_queue_create("pictures", DISPATCH_QUEUE_SERIAL);
		self.modalPresentationStyle = UIModalPresentationFullScreen;
	}
	return self;
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = UIColor.blackColor;
	self.picture = [[UIImageView alloc] initWithFrame:self.view.bounds];
	self.picture.contentMode = UIViewContentModeScaleAspectFit;
	[self.view addSubview:self.picture];
	self.label = bottom_label(self.view);
	PressView *v = [[PressView alloc] initWithFrame:self.view.bounds];
	__weak PictureController *me = self;
	v.pressed = ^BOOL(UIPressType t) { return [me press:t]; };
	[self.view addSubview:v];
	[self go:0];
}

- (BOOL)press:(UIPressType)t
{
	switch (t) {
	case UIPressTypeLeftArrow: [self go:-1]; return YES;
	case UIPressTypeRightArrow: [self go:1]; return YES;
	case UIPressTypeSelect: self.label.hidden = !self.label.hidden; return YES;
	case UIPressTypePlayPause: {
		__weak PictureController *me = self;
		if (self.show) {
			[self.show invalidate];
			self.show = nil;
		} else {
			self.show = [NSTimer scheduledTimerWithTimeInterval:6 repeats:YES block:^(NSTimer *x) { (void)x; [me go:1]; }];
		}
		UIApplication.sharedApplication.idleTimerDisabled = self.show != nil;
		self.label.hidden = self.show != nil;
		return YES;
	}
	case UIPressTypeMenu: {
		[self.show invalidate];
		UIApplication.sharedApplication.idleTimerDisabled = NO;
		SMBShare *s = self.share;
		dispatch_async(self.queue, ^{ [s close]; });
		[self dismissViewControllerAnimated:NO completion:nil];
		return YES;
	}
	default: return NO;
	}
}

- (void)go:(NSInteger)by
{
	NSUInteger n = self.paths.count;
	self.index = (self.index + n + (NSUInteger)by) % n;
	[self showIndex];
	[self load:self.index];
	[self load:(self.index + 1) % n];               /* the next one, so that it is there at once */
}

- (void)showIndex
{
	UIImage *i = [self.ready objectForKey:@(self.index)];
	NSString *name = self.paths[self.index].lastPathComponent;
	if (i) {
		self.picture.image = i;
	}
	self.label.text = [NSString stringWithFormat:@"%@   %lu of %lu%@", name, (unsigned long)self.index + 1,
	    (unsigned long)self.paths.count, i ? @"" : @"   \u2026"];
}

/* on the queue, unless it is there or has been passed by */
- (void)load:(NSUInteger)index
{
	if ([self.ready objectForKey:@(index)]) {
		return;
	}
	__weak PictureController *weak = self;
	dispatch_async(self.queue, ^{
		__block BOOL wanted = NO;
		PictureController *me = weak;
		dispatch_sync(dispatch_get_main_queue(), ^{
			wanted = me && ![me.ready objectForKey:@(index)] && (index == me.index || index == (me.index + 1) % me.paths.count);
		});
		if (!wanted) {
			return;
		}
		NSError *e = nil;
		NSData *d = read_whole(me.share, me.paths[index], BIGGEST, NO, &e);
		UIImage *image = nil;
		CGImageSourceRef s = d ? CGImageSourceCreateWithData((CFDataRef)d, NULL) : NULL;
		if (s) {
			/* no larger than the screen, the right way up, and decoded here rather than on the main thread */
			CGImageRef c = CGImageSourceCreateThumbnailAtIndex(s, 0, (CFDictionaryRef)@{
				(id)kCGImageSourceCreateThumbnailFromImageAlways: @YES,
				(id)kCGImageSourceCreateThumbnailWithTransform: @YES,
				(id)kCGImageSourceShouldCacheImmediately: @YES,
				(id)kCGImageSourceThumbnailMaxPixelSize: @1920});
			if (c) {
				image = [UIImage imageWithCGImage:c];
				CGImageRelease(c);
			}
			CFRelease(s);
		}
		dispatch_async(dispatch_get_main_queue(), ^{
			if (image) {
				[me.ready setObject:image forKey:@(index)];
			}
			if (index == me.index) {
				[me showIndex];
				if (!image) {
					me.picture.image = nil;
					me.label.hidden = NO;
					me.label.text = [NSString stringWithFormat:@"%@: %@", me.paths[index].lastPathComponent,
					    e.localizedDescription ?: @"tvOS can't read this picture."];
				}
			}
		});
	});
}

@end

/* Text and PDF */

@interface DocumentController ()
@property (nonatomic) SMBShare *share;
@property (nonatomic, copy) NSString *path;
@property (nonatomic) BOOL pdf, wide;
@property (nonatomic) UIScrollView *scroll;
@property (nonatomic) UIImageView *page;
@property (nonatomic) UILabel *label;
@property (nonatomic) size_t number;
@property (nonatomic) dispatch_queue_t queue;
@end

@implementation DocumentController {
	CGPDFDocumentRef doc;
}

- (instancetype)initWithLogin:(SMBLogin *)login share:(NSString *)share path:(NSString *)path pdf:(BOOL)pdf
{
	if ((self = [super init])) {
		self.share = [[SMBShare alloc] initWithLogin:login share:share];
		self.path = path;
		self.pdf = pdf;
		self.queue = dispatch_queue_create("document", DISPATCH_QUEUE_SERIAL);
		self.modalPresentationStyle = UIModalPresentationFullScreen;
	}
	return self;
}

- (void)dealloc
{
	CGPDFDocumentRelease(doc);
}

- (void)viewDidLoad
{
	[super viewDidLoad];
	self.view.backgroundColor = [UIColor colorWithWhite:0.08 alpha:1];
	if (self.pdf) {
		self.scroll = [[UIScrollView alloc] initWithFrame:self.view.bounds];
		self.page = [UIImageView new];
		[self.scroll addSubview:self.page];
	} else {
		UITextView *t = [[UITextView alloc] initWithFrame:self.view.bounds];
		t.font = [UIFont monospacedSystemFontOfSize:27 weight:UIFontWeightRegular];
		t.textColor = UIColor.whiteColor;
		t.backgroundColor = UIColor.clearColor;
		t.textContainerInset = UIEdgeInsetsMake(60, 90, 90, 90);
		self.scroll = t;
	}
	self.scroll.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
	[self.view addSubview:self.scroll];
	self.label = bottom_label(self.view);
	self.label.text = [self.path.lastPathComponent stringByAppendingString:@"   \u2026"];
	PressView *v = [[PressView alloc] initWithFrame:self.view.bounds];
	__weak DocumentController *me = self;
	v.pressed = ^BOOL(UIPressType t) { return [me press:t]; };
	[self.view addSubview:v];

	SMBShare *share = self.share;
	NSString *path = self.path;
	BOOL pdf = self.pdf;
	dispatch_async(self.queue, ^{
		NSError *e = nil;
		NSData *d = read_whole(share, path, pdf ? BIGGEST : MOST_TEXT, !pdf, &e);
		[share close];
		NSString *text = nil;
		if (d && !pdf) {
			/* a cut in the middle of a letter spoils UTF-8: up to three bytes less then */
			for (NSUInteger less = 0; !text && less < 4 && less <= d.length; less++) {
				text = [[NSString alloc] initWithData:[d subdataWithRange:NSMakeRange(0, d.length - less)] encoding:NSUTF8StringEncoding];
			}
			text = text ?: [[NSString alloc] initWithData:d encoding:NSWindowsCP1252StringEncoding]
			    ?: [[NSString alloc] initWithData:d encoding:NSISOLatin1StringEncoding];
		}
		dispatch_async(dispatch_get_main_queue(), ^{ [me got:d text:text error:e]; });
	});
}

- (void)got:(NSData *)d text:(NSString *)text error:(NSError *)e
{
	if (!d) {
		self.label.text = e.localizedDescription;
	} else if (!self.pdf) {
		((UITextView *)self.scroll).text = text;
		self.label.text = [self.path.lastPathComponent stringByAppendingString:d.length == MOST_TEXT ? @"   (its first MB)" : @""];
	} else {
		CGDataProviderRef p = CGDataProviderCreateWithCFData((CFDataRef)d);
		doc = CGPDFDocumentCreateWithProvider(p);
		CGDataProviderRelease(p);
		if (!doc || !CGPDFDocumentGetNumberOfPages(doc)) {
			self.label.text = @"This PDF can't be read.";
		} else if (!CGPDFDocumentIsUnlocked(doc) && !CGPDFDocumentUnlockWithPassword(doc, "")) {
			self.label.text = @"This PDF needs a password.";
		} else {
			self.number = 1;
			[self draw];
		}
	}
}

- (void)draw
{
	if (!self.number) {
		return;
	}
	CGPDFPageRef page = CGPDFDocumentGetPage(doc, self.number);
	CGRect box = CGPDFPageGetBoxRect(page, kCGPDFCropBox);
	BOOL turned = CGPDFPageGetRotationAngle(page) % 180 != 0;
	CGFloat w = turned ? box.size.height : box.size.width, h = turned ? box.size.width : box.size.height;
	if (!page || w <= 0 || h <= 0) {
		self.label.text = @"This page can't be drawn.";
		return;
	}
	CGFloat scale = MIN(self.wide ? 1600 / w : MIN(1020 / h, 1920 / w), 8000 / h);
	CGSize size = CGSizeMake(floor(w * scale), floor(h * scale));
	UIGraphicsImageRendererFormat *f = [UIGraphicsImageRendererFormat preferredFormat];
	f.opaque = YES;
	f.scale = 1;
	self.page.image = [[[UIGraphicsImageRenderer alloc] initWithSize:size format:f] imageWithActions:^(UIGraphicsImageRendererContext *r) {
		CGContextRef c = r.CGContext;
		[UIColor.whiteColor setFill];
		CGContextFillRect(c, CGRectMake(0, 0, size.width, size.height));
		CGContextTranslateCTM(c, 0, size.height);
		CGContextScaleCTM(c, scale, -scale);
		/* (GetDrawingTransform turns the page but never enlarges it: the scale above does that) */
		CGContextConcatCTM(c, CGPDFPageGetDrawingTransform(page, kCGPDFCropBox, CGRectMake(0, 0, w, h), 0, true));
		CGContextDrawPDFPage(c, page);
	}];
	self.page.frame = CGRectMake((1920 - size.width) / 2, self.wide ? 0 : (1020 - size.height) / 2, size.width, size.height);
	self.scroll.contentSize = CGSizeMake(1920, MAX(1080, size.height + 60));
	self.scroll.contentOffset = CGPointZero;
	self.label.text = [NSString stringWithFormat:@"%@   page %zu of %zu", self.path.lastPathComponent, self.number,
	    CGPDFDocumentGetNumberOfPages(doc)];
}

- (BOOL)press:(UIPressType)t
{
	CGFloat most = MAX(0, self.scroll.contentSize.height - self.scroll.bounds.size.height), y = self.scroll.contentOffset.y;
	switch (t) {
	case UIPressTypeUpArrow:
	case UIPressTypeDownArrow:
		self.scroll.contentOffset = CGPointMake(0, MIN(most, MAX(0, y + (t == UIPressTypeUpArrow ? -400 : 400))));
		return YES;
	case UIPressTypeLeftArrow:
	case UIPressTypeRightArrow: {
		size_t to = self.number + (t == UIPressTypeLeftArrow ? -1 : 1);
		if (self.number && to >= 1 && to <= CGPDFDocumentGetNumberOfPages(doc)) {
			self.number = to;
			[self draw];
		}
		return YES;
	}
	case UIPressTypeSelect:
		self.wide = !self.wide;
		if (self.pdf) {
			[self draw];
		}
		return YES;
	case UIPressTypeMenu:
		[self dismissViewControllerAnimated:NO completion:nil];
		return YES;
	default: return NO;
	}
}

@end

/*
 * A file on a share as an AVAsset: AVFoundation asks for parts of an address it doesn't know (smbfile:), and gets them read
 * over SMB. It asks for "all from here to the end" while it looks elsewhere too, so the open requests take turns, a piece
 * each, and one it no longer wants is left.
 */
@interface FileLoader : NSObject <AVAssetResourceLoaderDelegate>
@property (nonatomic) SMBShare *share;
@property (nonatomic, copy) NSString *path;
@property (nonatomic) dispatch_queue_t asked, reads;
@property (nonatomic) NSMutableArray<AVAssetResourceLoadingRequest *> *open;     /* @synchronized on itself */
@property (nonatomic) int64_t size;
@property (nonatomic) BOOL reading;
@end

@implementation FileLoader

- (void)dealloc
{
	/* (the queues don't hold it, so nothing is being read now) */
	SMBShare *s = self.share;
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ [s close]; });
}

- (BOOL)resourceLoader:(AVAssetResourceLoader *)loader shouldWaitForLoadingOfRequestedResource:(AVAssetResourceLoadingRequest *)r
{
	(void)loader;
	@synchronized (self.open) {
		[self.open addObject:r];
		if (self.reading) {
			return YES;
		}
		self.reading = YES;
	}
	dispatch_async(self.reads, ^{ [self work]; });
	return YES;
}

- (void)work
{
	for (NSUInteger turn = 0;; turn++) {
		@autoreleasepool {
			AVAssetResourceLoadingRequest *r;
			@synchronized (self.open) {
				for (NSUInteger i = self.open.count; i-- > 0;) {
					if (self.open[i].isCancelled || self.open[i].isFinished) {
						[self.open removeObjectAtIndex:i];
					}
				}
				if (!self.open.count) {
					self.reading = NO;
					return;
				}
				r = self.open[turn % self.open.count];
			}
			[self piece:r];
		}
	}
}

- (void)piece:(AVAssetResourceLoadingRequest *)r
{
	NSError *e = nil;
	if (self.size < 0 && (self.size = [self.share sizeOf:self.path error:&e]) < 0) {
		[r finishLoadingWithError:e];
		return;
	}
	AVAssetResourceLoadingContentInformationRequest *info = r.contentInformationRequest;
	if (info && !info.contentLength) {
		info.contentType = [UTType typeWithFilenameExtension:self.path.pathExtension].identifier;
		info.contentLength = self.size;
		info.byteRangeAccessSupported = YES;
	}
	AVAssetResourceLoadingDataRequest *d = r.dataRequest;
	int64_t end = d.requestsAllDataToEndOfResource ? self.size : MIN(self.size, d.requestedOffset + d.requestedLength);
	int64_t left = d ? end - d.currentOffset : 0;
	if (left > 0) {
		NSData *data = [self.share read:self.path at:(uint64_t)d.currentOffset length:(size_t)MIN(left, 256 << 10) error:&e];
		if (!data.length) {
			NSLog(@"FilesTV: read at %lld: %@", d.currentOffset, e.localizedDescription ?: @"the file has become shorter");
			[r finishLoadingWithError:e ?: [NSError errorWithDomain:SMBErrorDomain code:EIO userInfo:nil]];
			return;
		}
		[d respondWithData:data];
		left -= (int64_t)data.length;
	}
	if (left <= 0) {
		[r finishLoading];
	}
}

@end

PlayerController *
file_player(SMBLogin *login, NSString *share, NSArray<NSString *> *paths, NSUInteger index, BOOL sound)
{
	NSString *path = paths[index];
	FileLoader *l = [FileLoader new];
	l.share = [[SMBShare alloc] initWithLogin:login share:share];
	l.path = path;
	l.size = -1;
	l.open = [NSMutableArray array];
	l.asked = dispatch_queue_create("asked", DISPATCH_QUEUE_SERIAL);
	l.reads = dispatch_queue_create("reads", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));

	NSURLComponents *u = [NSURLComponents new];
	u.scheme = @"smbfile";
	u.host = @"share";
	u.path = [@"/" stringByAppendingString:path.lastPathComponent];
	AVURLAsset *asset = [AVURLAsset URLAssetWithURL:u.URL options:nil];
	[asset.resourceLoader setDelegate:l queue:l.asked];
	NSString *folder = path.stringByDeletingLastPathComponent;
	PlayerController *p = [[PlayerController alloc] initWithAsset:asset title:path.lastPathComponent
	    subtitle:folder.length ? [NSString stringWithFormat:@"%@/%@", share, folder] : share start:0];
	p.keep = l;
	if (sound) {
		p.artwork = [[UIImage systemImageNamed:@"music.note" withConfiguration:
		    [UIImageSymbolConfiguration configurationWithPointSize:260]] imageWithTintColor:UIColor.systemOrangeColor
		    renderingMode:UIImageRenderingModeAlwaysOriginal];
		p.next = ^PlayerController *{
			return index + 1 < paths.count ? file_player(login, share, paths, index + 1, YES) : nil;
		};
	}
	return p;
}
