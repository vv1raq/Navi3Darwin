// Navi3MetalCommandBuffer.m

#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalRenderEncoder.h"

// Rust FFI
extern int navi3_submit(void *queue_handle, void **cmds, uint32_t count);

@implementation Navi3MetalCommandBuffer

- (instancetype)initWithQueue:(Navi3MetalCommandQueue *)queue {
    self = [super init];
    if (self) {
        _queue = queue;
        _committed = NO;
        _completed = NO;
        _recordedCommands = [NSMutableArray array];
    }
    return self;
}

- (void)recordEncoderCommands:(NSArray<NSDictionary *> *)commands {
    [self.recordedCommands addObject:commands];
}

- (nullable id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc {
    return [[Navi3MetalRenderEncoder alloc] initWithCommandBuffer:self
                                                        descriptor:desc];
}

- (nullable id<MTLComputeCommandEncoder>)computeCommandEncoder {
    // TODO: translate to Vulkan compute pipeline.
    return nil;
}

- (nullable id<MTLBlitCommandEncoder>)blitCommandEncoder {
    // TODO: translate to Vulkan copy commands.
    return nil;
}

- (void)commit {
    if (self.committed) {
        return;
    }
    self.committed = YES;

    // Real path: encode `recordedCommands` into VkCommandBuffer and call
    // vkQueueSubmit. For bring-up, the Rust side gets an empty submit so
    // the dext/queue path is exercised.
    if (self.queue.handle != NULL) {
        void *cmds[1] = { NULL };
        navi3_submit(self.queue.handle, cmds, 0);
    }
    self.completed = YES;
}

- (void)waitUntilCompleted {
    if (!self.committed) {
        [self commit];
    }
}

- (void)waitUntilScheduled {
    [self waitUntilCompleted];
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
