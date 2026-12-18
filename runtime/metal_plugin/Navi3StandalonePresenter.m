#import "Navi3StandalonePresenter.h"
#import "Navi3MetalLayer.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalDrawable.h"

#if defined(__APPLE__)
#import <TargetConditionals.h>
#endif

#if defined(__APPLE__) && (!defined(TARGET_OS_OSX) || TARGET_OS_OSX)
#import <AppKit/AppKit.h>
#endif

@interface Navi3StandalonePresenter ()
@property (nonatomic, strong) Navi3MetalLayer *layer;
@property (nonatomic, strong, nullable) NSWindow *window;
@property (nonatomic, assign) BOOL headless;
@end

@implementation Navi3StandalonePresenter

- (instancetype)initWithDevice:(Navi3MetalDevice *)device
                          size:(CGSize)size
                         title:(nullable NSString *)title {
    if ((self = [super init])) {
        _headless = NO;
        _layer = [[Navi3MetalLayer alloc] init];
        _layer.device = (id<MTLDevice>)device;
        _layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        _layer.drawableSize = size;
        _layer.framebufferOnly = NO;
        _layer.presentMode = Navi3PresentModeIOSurfaceAndScanout;

#if defined(__APPLE__) && (!defined(TARGET_OS_OSX) || TARGET_OS_OSX)
        NSRect rect = NSMakeRect(0, 0, size.width, size.height);
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        _window = [[NSWindow alloc] initWithContentRect:rect
                                              styleMask:style
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
        _window.title = title ?: @"Navi3Darwin Standalone WSI";
        NSView *content = [[NSView alloc] initWithFrame:rect];
        [content setWantsLayer:YES];
        content.layer = _layer;
        _layer.frame = content.bounds;
        _layer.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
        _layer.contentsScale = _window.backingScaleFactor;
        _window.contentView = content;
        [_window center];
#else
        (void)title;
#endif
    }
    return self;
}

- (instancetype)initHeadlessWithDevice:(Navi3MetalDevice *)device
                                  size:(CGSize)size
                           pixelFormat:(MTLPixelFormat)pixelFormat {
    if ((self = [super init])) {
        _headless = YES;
        _layer = [[Navi3MetalLayer alloc] init];
        _layer.device = (id<MTLDevice>)device;
        _layer.pixelFormat = pixelFormat;
        _layer.drawableSize = size;
        _layer.framebufferOnly = NO;
        _layer.presentMode = Navi3PresentModeScanoutOnly;
    }
    return self;
}

- (void)presentIOSurface:(IOSurfaceRef)iosurface width:(NSUInteger)width height:(NSUInteger)height {
    if (!iosurface) return;
    (void)width; (void)height;
    // Publish IOSurface directly as layer contents. This is the standalone
    // scanout/WSI path for externally-produced frames.
    if (_layer.presentMode == Navi3PresentModeScanoutOnly) {
        if (_layer.scanoutHandler) {
            _layer.scanoutHandler(nil, iosurface, width, height, IOSurfaceGetBytesPerRow(iosurface));
        }
        return;
    }
    CFRetain(iosurface);
    dispatch_async(dispatch_get_main_queue(), ^{
        self.layer.contents = (__bridge id)iosurface;
        [self.layer setNeedsDisplay];
        CFRelease(iosurface);
    });
}

- (nullable IOSurfaceRef)currentIOSurface {
    return _layer.currentIOSurface;
}

- (void)showWindow {
#if defined(__APPLE__) && (!defined(TARGET_OS_OSX) || TARGET_OS_OSX)
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
#endif
}

- (void)close {
#if defined(__APPLE__) && (!defined(TARGET_OS_OSX) || TARGET_OS_OSX)
    [_window orderOut:nil];
    _window = nil;
#endif
}

@end
