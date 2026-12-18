#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalTexture : NSObject <MTLTexture>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
@property (nonatomic, assign, readonly, nullable) IOSurfaceRef iosurface;
@property (nonatomic, assign, readonly) NSUInteger iosurfacePlane;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLTextureDescriptor *)descriptor;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device parent:(Navi3MetalTexture *)parent descriptor:(MTLTextureDescriptor *)descriptor;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLTextureDescriptor *)descriptor iosurface:(nullable IOSurfaceRef)iosurface plane:(NSUInteger)plane;

/// Internal: associate an IOSurface backing store (used by Navi3MetalLayer).
- (void)_setIOSurface:(nullable IOSurfaceRef)iosurface;
@end
NS_ASSUME_NONNULL_END
