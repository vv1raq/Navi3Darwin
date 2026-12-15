// Navi3MetalRenderEncoder.h
// Minimal render encoder: records draw calls as Vulkan-like command items.

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalCommandBuffer;

@interface Navi3MetalRenderEncoder : NSObject <MTLRenderCommandEncoder>

@property (nonatomic, weak, readonly) Navi3MetalCommandBuffer *commandBuffer;
@property (nonatomic, assign, readonly) NSUInteger drawCount;

- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb
                             descriptor:(MTLRenderPassDescriptor *)desc;

@end

NS_ASSUME_NONNULL_END
