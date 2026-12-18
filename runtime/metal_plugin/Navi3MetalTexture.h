#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalTexture : NSObject <MTLTexture>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLTextureDescriptor *)descriptor;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device parent:(Navi3MetalTexture *)parent descriptor:(MTLTextureDescriptor *)descriptor;
@end
NS_ASSUME_NONNULL_END
