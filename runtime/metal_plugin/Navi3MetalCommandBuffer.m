// Navi3MetalCommandBuffer.m
// For now only commits and completes; actual Vulkan command encoding
// will be added once RADV exposes a real VkDevice on top of the dext.

#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalCommandQueue.h"

@implementation Navi3MetalCommandBuffer

- (instancetype)initWithQueue:(Navi3MetalCommandQueue *)queue {
    self = [super init];
    if (self) {
        _queue = queue;
        _committed = NO;
        _completed = NO;
    }
    return self;
}

- (void)commit {
    if (self.committed) {
        return;
    }
    self.committed = YES;
    // TODO: encode Vulkan commands into a VkCommandBuffer and submit.
    self.completed = YES;
}

- (void)waitUntilCompleted {
    if (!self.committed) {
        [self commit];
    }
    // Synchronous stub: real impl waits on a Vulkan fence.
}

- (void)waitUntilScheduled {
    [self waitUntilCompleted];
}

- (nullable id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc {
    // TODO: translate MTLRenderPassDescriptor to Vulkan render pass.
    return nil;
}

- (nullable id<MTLComputeCommandEncoder>)computeCommandEncoder {
    // TODO: translate to Vulkan compute pipeline.
    return nil;
}

- (nullable id<MTLBlitCommandEncoder>)blitCommandEncoder {
    // TODO: translate to Vulkan copy commands.
    return nil;
}

- (void)presentDrawable:(id<MTLDrawable>)drawable {
    // TODO: present via IOMFB / DCN 3.2 once display bring-up is done.
}

- (void)presentDrawable:(id<MTLDrawable>)drawable
             afterMinimumDuration:(CFTimeInterval)duration {
    // TODO
}

- (void)addCompletedHandler:(MTLCommandBufferHandler)block {
    // TODO: call block after fence signals.
}

- (void)addScheduledHandler:(MTLCommandBufferHandler)block {
    // TODO
}

@end
