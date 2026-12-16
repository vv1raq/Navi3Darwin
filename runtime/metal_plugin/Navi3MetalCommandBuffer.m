// Navi3MetalCommandBuffer.m
//
// Records encoded commands and completes submissions synchronously. There is
// no Vulkan/PM4 translation yet, so a command buffer that contains recorded
// work finishes in the error state instead of pretending the work ran. An
// empty command buffer still performs an empty `navi3_submit` call to exercise
// the queue path.

#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalRenderEncoder.h"

// Rust FFI (runtime/src/metal/mod.rs).
extern int navi3_submit(void *queue_handle, void **cmds, uint32_t count);

enum {
    NAVI3_SUBMIT_OK = 0,
    NAVI3_SUBMIT_INVALID = -1,
    NAVI3_SUBMIT_UNSUPPORTED = -2,
};

@implementation Navi3MetalCommandBuffer {
    NSMutableArray *_scheduledHandlers;
    NSMutableArray *_completedHandlers;
    MTLCommandBufferStatus _status;
    NSError *_error;
}

- (instancetype)initWithQueue:(Navi3MetalCommandQueue *)queue {
    self = [super init];
    if (self) {
        _queue = queue;
        _committed = NO;
        _completed = NO;
        _status = MTLCommandBufferStatusNotEnqueued;
        _error = nil;
        _recordedCommands = [NSMutableArray array];
        _scheduledHandlers = [NSMutableArray array];
        _completedHandlers = [NSMutableArray array];
    }
    return self;
}

- (MTLCommandBufferStatus)status {
    return _status;
}

- (nullable NSError *)error {
    return _error;
}

- (void)recordEncoderCommands:(NSArray<NSDictionary *> *)commands {
    if (self.committed || commands.count == 0) {
        return;
    }
    [self.recordedCommands addObject:commands];
}

- (nullable id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc {
    if (self.committed || desc == nil) {
        return nil;
    }
    return [[Navi3MetalRenderEncoder alloc] initWithCommandBuffer:self
                                                        descriptor:desc];
}

- (nullable id<MTLComputeCommandEncoder>)computeCommandEncoder {
    // No compute pipeline translation yet.
    return nil;
}

- (nullable id<MTLBlitCommandEncoder>)blitCommandEncoder {
    // No copy/blit translation yet.
    return nil;
}

- (void)runScheduledHandlers {
    NSArray *handlers = [_scheduledHandlers copy];
    [_scheduledHandlers removeAllObjects];
    for (MTLCommandBufferHandler handler in handlers) {
        handler(self);
    }
}

- (void)runCompletedHandlers {
    NSArray *handlers = [_completedHandlers copy];
    [_completedHandlers removeAllObjects];
    for (MTLCommandBufferHandler handler in handlers) {
        handler(self);
    }
}

- (void)commit {
    if (self.committed) {
        return;
    }
    self.committed = YES;
    _status = MTLCommandBufferStatusCommitted;

    if (self.recordedCommands.count > 0) {
        // There is real recorded work, but no translation/submit path. Do not
        // call the empty-submit helper and do not report success.
        _status = MTLCommandBufferStatusError;
        _error = [NSError errorWithDomain:@"Navi3Metal"
                                     code:NAVI3_SUBMIT_UNSUPPORTED
                                 userInfo:@{
            NSLocalizedDescriptionKey:
                @"Metal command translation is not implemented; recorded commands were not submitted"
        }];
    } else if (self.queue.handle == NULL) {
        _status = MTLCommandBufferStatusError;
        _error = [NSError errorWithDomain:@"Navi3Metal"
                                     code:NAVI3_SUBMIT_INVALID
                                 userInfo:@{
            NSLocalizedDescriptionKey: @"Command queue has no device handle"
        }];
    } else {
        int rc = navi3_submit(self.queue.handle, NULL, 0);
        if (rc == NAVI3_SUBMIT_OK) {
            _status = MTLCommandBufferStatusCompleted;
        } else {
            _status = MTLCommandBufferStatusError;
            _error = [NSError errorWithDomain:@"Navi3Metal"
                                         code:rc
                                     userInfo:@{
                NSLocalizedDescriptionKey: @"Empty queue submission failed"
            }];
        }
    }

    self.completed = (_status == MTLCommandBufferStatusCompleted);
    [self runScheduledHandlers];
    [self runCompletedHandlers];
}

- (void)enqueue {
    if (!self.committed) {
        _status = MTLCommandBufferStatusEnqueued;
    }
}

- (void)waitUntilCompleted {
    if (!self.committed) {
        [self commit];
    }
}

- (void)waitUntilScheduled {
    if (!self.committed) {
        [self commit];
    }
}

- (void)presentDrawable:(id<MTLDrawable>)drawable {
    // No scanout/WSI path: the drawable is not presented.
}

- (void)presentDrawable:(id<MTLDrawable>)drawable
    afterMinimumDuration:(CFTimeInterval)duration {
    // No scanout/WSI path: the drawable is not presented.
}

- (void)addCompletedHandler:(MTLCommandBufferHandler)block {
    if (block == nil) {
        return;
    }
    if (self.committed) {
        // Work completes synchronously, so a late handler can run immediately.
        block(self);
        return;
    }
    [_completedHandlers addObject:[block copy]];
}

- (void)addScheduledHandler:(MTLCommandBufferHandler)block {
    if (block == nil) {
        return;
    }
    if (self.committed) {
        block(self);
        return;
    }
    [_scheduledHandlers addObject:[block copy]];
}

@end
