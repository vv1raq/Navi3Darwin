#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalLayer;
@class Navi3MetalTexture;
@class Navi3MetalDevice;

/// A CAMetalDrawable-compatible drawable backed by a Navi3MetalTexture and an
/// optional IOSurface for standalone scanout / cross-process sharing.
///
/// Presentation is coordinated by the owning Navi3MetalLayer. The drawable can
/// also be presented through a standalone WSI presenter without a system
/// CAMetalLayer.
@interface Navi3MetalDrawable : NSObject <CAMetalDrawable>

@property (nonatomic, weak, readonly, nullable) Navi3MetalLayer *layer;
@property (nonatomic, strong, readonly) Navi3MetalTexture *navi3Texture;
@property (nonatomic, strong, readonly) id<MTLTexture> texture;
@property (nonatomic, assign, readonly) NSUInteger drawableID;
@property (nonatomic, assign, readonly) IOSurfaceRef iosurface;
@property (nonatomic, assign, readonly) void *sharedEventHandle; // opaque, reserved
@property (nonatomic, strong, readonly, nullable) id<MTLSharedEvent> sharedEvent;
@property (nonatomic, assign, readonly) uint64_t sharedEventSignalValue;
@property (nonatomic, assign, readonly) CFTimeInterval presentedTime;
@property (nonatomic, assign, readonly) BOOL presented;

- (instancetype)initWithLayer:(Navi3MetalLayer *)layer
                       device:(Navi3MetalDevice *)device
                      texture:(Navi3MetalTexture *)texture
                    iosurface:(nullable IOSurfaceRef)iosurface
                   drawableID:(NSUInteger)drawableID;

- (void)present;
- (void)presentAtTime:(CFTimeInterval)presentationTime;
- (void)presentAfterMinimumDuration:(CFTimeInterval)duration;
- (void)addPresentedHandler:(void (^)(id<MTLDrawable>))block;

@end

NS_ASSUME_NONNULL_END
