#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalTexture;
@interface Navi3MetalDevice : NSObject <MTLDevice>
@property (nonatomic, assign, readonly) void *dextHandle;
@property (nonatomic, assign, readonly, nullable) void *vulkanHandle;
- (instancetype)initWithDextHandle:(void *)handle;
- (id<MTLTexture>)newTextureViewFrom:(Navi3MetalTexture *)parent descriptor:(MTLTextureDescriptor *)descriptor;
@end
NS_ASSUME_NONNULL_END
