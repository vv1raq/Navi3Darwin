#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>

@class NSWindow;

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalDevice;
@class Navi3MetalLayer;
@class Navi3MetalDrawable;

/// Standalone WSI presenter for Navi3Darwin.
///
/// This provides a presentation path that does not depend on the system
/// CAMetalLayer. Frames are presented as IOSurfaces and can be:
///  - displayed in a standalone NSWindow (AppKit, macOS)
///  - forwarded to a scanout sink / callback (headless)
///  - inspected as the latest IOSurface for external scanout
@interface Navi3StandalonePresenter : NSObject

@property (nonatomic, strong, readonly) Navi3MetalLayer *layer;
@property (nonatomic, strong, readonly, nullable) NSWindow *window;
@property (nonatomic, assign, readonly) BOOL headless;

/// Create a presenter that hosts a Navi3MetalLayer in a standalone NSWindow.
- (instancetype)initWithDevice:(Navi3MetalDevice *)device
                          size:(CGSize)size
                         title:(nullable NSString *)title;

/// Create a headless presenter (no window). Use scanoutHandler/scanoutSink on
/// the layer to consume frames.
- (instancetype)initHeadlessWithDevice:(Navi3MetalDevice *)device
                                  size:(CGSize)size
                           pixelFormat:(MTLPixelFormat)pixelFormat;

/// Convenience: present an already-rendered IOSurface as the current frame.
/// This bypasses drawable rendering and is useful for external scanout paths.
- (void)presentIOSurface:(IOSurfaceRef)iosurface width:(NSUInteger)width height:(NSUInteger)height;

/// Current IOSurface being displayed.
- (nullable IOSurfaceRef)currentIOSurface;

- (void)showWindow;
- (void)close;

@end

NS_ASSUME_NONNULL_END
