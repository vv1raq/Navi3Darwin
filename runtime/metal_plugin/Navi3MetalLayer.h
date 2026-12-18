#import <QuartzCore/QuartzCore.h>
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalDevice;
@class Navi3MetalDrawable;
@class Navi3MetalTexture;
@protocol Navi3MetalLayerDelegate;

typedef NS_ENUM(NSUInteger, Navi3PresentMode) {
    /// Copy rendered texture bytes into the IOSurface and publish it as the
    /// layer's contents. Works for standalone WSI and CALayer hosts.
    Navi3PresentModeIOSurfaceContents = 0,

    /// Only invoke the scanout handler / callbacks. No CALayer contents update.
    /// Useful for headless scanout or external display ownership.
    Navi3PresentModeScanoutOnly = 1,

    /// Do both IOSurface contents publishing and scanout callback.
    Navi3PresentModeIOSurfaceAndScanout = 2,
};

/// A scanout sink receives presented drawables/IOSurfaces. This is the
/// "standalone WSI" hook: a display controller, DCN scanout bridge, or
/// compositor can consume frames without WindowServer's CAMetalLayer.
@protocol Navi3MetalScanoutSink <NSObject>
@optional
- (void)navi3PresentDrawable:(Navi3MetalDrawable *_Nullable)drawable
                   iosurface:(nullable IOSurfaceRef)iosurface
                      pixels:(nullable const void *)pixels
                 bytesPerRow:(NSUInteger)bytesPerRow
                       width:(NSUInteger)width
                      height:(NSUInteger)height
                 pixelFormat:(MTLPixelFormat)pixelFormat;
@end

/// Custom CAMetalLayer-compatible layer for the Navi3 Metal backend.
///
/// This is the standalone WSI surface for Navi3Darwin: it vends
/// CAMetalDrawable-compatible drawables backed by Navi3MetalTexture and
/// IOSurface, and presents them either by publishing IOSurface contents or by
/// forwarding to a scanout sink.
@interface Navi3MetalLayer : CALayer

@property (nonatomic, strong, nullable) id<MTLDevice> device;
@property (nonatomic, assign) MTLPixelFormat pixelFormat;
@property (nonatomic, assign) CGSize drawableSize;
@property (nonatomic, assign) BOOL framebufferOnly;
@property (nonatomic, assign) NSUInteger maximumDrawableCount;
@property (nonatomic, assign) BOOL presentsWithTransaction;
@property (nonatomic, assign) BOOL displaySyncEnabled;
@property (nonatomic, assign) BOOL allowsNextDrawableTimeout;
@property (nonatomic, assign) CGColorSpaceRef colorspace;
@property (nonatomic, assign) Navi3PresentMode presentMode;
@property (nonatomic, weak, nullable) id<Navi3MetalScanoutSink> scanoutSink;
@property (nonatomic, copy, nullable) void (^scanoutHandler)(Navi3MetalDrawable *_Nullable drawable,
                                                         IOSurfaceRef _Nullable iosurface,
                                                         NSUInteger width,
                                                         NSUInteger height,
                                                         NSUInteger bytesPerRow);

/// The most recently presented drawable (for inspection / scanout).
@property (nonatomic, strong, readonly, nullable) Navi3MetalDrawable *currentDrawable;
/// The most recently presented IOSurface.
@property (nonatomic, assign, readonly, nullable) IOSurfaceRef currentIOSurface;

/// Returns a drawable for rendering. Returns nil if the device is not a
/// Navi3MetalDevice or the pool is exhausted.
- (nullable id<CAMetalDrawable>)nextDrawable;

/// Forces drawable pool recreation on next nextDrawable.
- (void)invalidateDrawablePool;

/// Internal: called by Navi3MetalDrawable.
- (void)_presentDrawable:(Navi3MetalDrawable *)drawable
   afterMinimumDuration:(CFTimeInterval)duration
                  atTime:(CFTimeInterval)atTime;

@end

NS_ASSUME_NONNULL_END
