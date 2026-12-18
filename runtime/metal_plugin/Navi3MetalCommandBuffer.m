#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalRenderEncoder.h"
#import "Navi3MetalComputeEncoder.h"
#import "Navi3MetalBlitEncoder.h"
#import "Navi3MetalFFI.h"
#import "Navi3MetalRayTracing.h"

@implementation Navi3MetalCommandBuffer {
    MTLCommandBufferStatus _status;
    NSError *_error;
    NSMutableArray *_scheduled;
    NSMutableArray *_completed;
    BOOL _committed;
    double _gpuStart;
    double _gpuEnd;
}
- (instancetype)initWithHandle:(void *)handle queue:(Navi3MetalCommandQueue *)queue {
    if ((self=[super init])) {
        _handle = handle; _navi3Queue = queue; _status = MTLCommandBufferStatusNotEnqueued;
        _scheduled = [NSMutableArray array]; _completed = [NSMutableArray array];
    }
    return self;
}
- (void)dealloc { if (_handle) { navi3_cmdbuf_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Queue.device; }
- (id<MTLCommandQueue>)commandQueue { return (id)_navi3Queue; }
- (BOOL)retainedReferences { return YES; }
- (MTLCommandBufferErrorOption)errorOptions { return 0; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (CFTimeInterval)kernelStartTime { return 0; }
- (CFTimeInterval)kernelEndTime { return 0; }
- (CFTimeInterval)GPUStartTime { return _gpuStart; }
- (CFTimeInterval)GPUEndTime { return _gpuEnd; }
- (MTLCommandBufferStatus)status { return _status; }
- (NSError *)error { return _error; }
- (void)enqueue { if (_status==MTLCommandBufferStatusNotEnqueued) _status = MTLCommandBufferStatusEnqueued; }
- (void)commit {
    if (_committed) return;
    _committed = YES;
    _status = MTLCommandBufferStatusCommitted;
    _gpuStart = CFAbsoluteTimeGetCurrent();
    int rc = _handle ? navi3_cmdbuf_commit(_handle) : -1;
    _gpuEnd = CFAbsoluteTimeGetCurrent();
    if (rc == 0) {
        _status = MTLCommandBufferStatusScheduled;
        for (MTLCommandBufferHandler h in _scheduled) h(self);
        [_scheduled removeAllObjects];
        _status = MTLCommandBufferStatusCompleted;
    } else {
        const char *msg = navi3_last_error();
        _error = [NSError errorWithDomain:@"Navi3Metal" code:rc userInfo:@{NSLocalizedDescriptionKey: msg?[NSString stringWithUTF8String:msg]:@"Command buffer commit failed"}];
        _status = MTLCommandBufferStatusError;
        [_scheduled removeAllObjects];
    }
    for (MTLCommandBufferHandler h in _completed) h(self);
    [_completed removeAllObjects];
}
- (void)addScheduledHandler:(MTLCommandBufferHandler)block {
    if (!block) return;
    if (_status >= MTLCommandBufferStatusScheduled) { block(self); return; }
    [_scheduled addObject:[block copy]];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable {
    if (!drawable) return;
    id<MTLDrawable> d = drawable;
    [self addScheduledHandler:^(id<MTLCommandBuffer> cb) {
        (void)cb;
        [d present];
    }];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable atTime:(CFTimeInterval)presentationTime {
    if (!drawable) return;
    id<MTLDrawable> d = drawable;
    [self addScheduledHandler:^(id<MTLCommandBuffer> cb) {
        (void)cb;
        if ([d respondsToSelector:@selector(presentAtTime:)])
            [(id)d presentAtTime:presentationTime];
        else
            [d present];
    }];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)duration {
    if (!drawable) return;
    id<MTLDrawable> d = drawable;
    [self addScheduledHandler:^(id<MTLCommandBuffer> cb) {
        (void)cb;
        if ([d respondsToSelector:@selector(presentAfterMinimumDuration:)])
            [(id)d presentAfterMinimumDuration:duration];
        else
            [d present];
    }];
}
- (void)waitUntilScheduled { if(!_committed) [self commit]; }
- (void)addCompletedHandler:(MTLCommandBufferHandler)block { if(block) { if(_status==MTLCommandBufferStatusCompleted||_status==MTLCommandBufferStatusError) block(self); else [_completed addObject:[block copy]]; } }
- (void)waitUntilCompleted { if(!_committed) [self commit]; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
    if (!_handle) return nil;
    navi3_cmd_begin_blit(_handle);
    return [[Navi3MetalBlitEncoder alloc] initWithCommandBuffer:self];
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)renderPassDescriptor {
    if (!_handle || !renderPassDescriptor) return nil;
    return [[Navi3MetalRenderEncoder alloc] initWithCommandBuffer:self descriptor:renderPassDescriptor];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
    if (!_handle) return nil;
    navi3_cmd_begin_compute(_handle);
    return [[Navi3MetalComputeEncoder alloc] initWithCommandBuffer:self];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDescriptor:(MTLComputePassDescriptor *)computePassDescriptor { (void)computePassDescriptor; return [self computeCommandEncoder]; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoderWithDescriptor:(MTLBlitPassDescriptor *)blitPassDescriptor { (void)blitPassDescriptor; return [self blitCommandEncoder]; }
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value { (void)event; (void)value; }
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value { (void)event; (void)value; }
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)renderPassDescriptor { (void)renderPassDescriptor; return nil; }
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder { return nil; }
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoderWithDescriptor:(MTLResourceStatePassDescriptor *)resourceStatePassDescriptor { (void)resourceStatePassDescriptor; return nil; }
- (id<MTLAccelerationStructureCommandEncoder>)accelerationStructureCommandEncoder {
    return [[Navi3MetalAccelerationStructureCommandEncoder alloc] initWithCommandBuffer:self];
}
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup { }
@end
