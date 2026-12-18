#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalCommandBuffer;
@interface Navi3MetalRenderEncoder : NSObject <MTLRenderCommandEncoder>
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb descriptor:(MTLRenderPassDescriptor *)desc;
@end
NS_ASSUME_NONNULL_END
