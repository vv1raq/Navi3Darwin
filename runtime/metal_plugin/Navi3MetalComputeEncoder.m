#import "Navi3MetalComputeEncoder.h"
#include "Navi3Dispatch.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalSampler.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalFFI.h"
#import "Navi3MetalIndirectCommandBuffer.h"

static inline void *bufHandle(id<MTLBuffer> b) { return [b isKindOfClass:[Navi3MetalBuffer class]] ? ((Navi3MetalBuffer *)b).handle : NULL; }
static inline void *texHandle(id<MTLTexture> t) { return [t isKindOfClass:[Navi3MetalTexture class]] ? ((Navi3MetalTexture *)t).handle : NULL; }
static inline void *samplerHandle(id<MTLSamplerState> s) { return [s isKindOfClass:[Navi3MetalSampler class]] ? ((Navi3MetalSampler *)s).handle : NULL; }

@implementation Navi3MetalComputeEncoder {
    Navi3MetalCommandBuffer *_cb;
    Navi3MetalComputePipeline *_pipeline;
    BOOL _ended;
    NSMutableArray<Navi3MetalBuffer *> *_transientBuffers;
}
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb { if((self=[super init])) { _cb=cb; _transientBuffers=[NSMutableArray array]; } return self; }
- (id<MTLDevice>)device { return (id)_cb.device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (void)endEncoding { if(!_ended){ _ended=YES; navi3_cmd_end_encoding(_cb.handle);} }
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup { }
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state {
    if ([state isKindOfClass:[Navi3MetalComputePipeline class]]) {
        _pipeline = (Navi3MetalComputePipeline*)state;
        navi3_cmd_set_compute_pipeline(_cb.handle, _pipeline.handle);
    }
}
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (!bytes || length == 0) { navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, NULL, 0); return; }
    Navi3MetalDevice *dev = (Navi3MetalDevice *)_cb.device;
    if (!dev || !dev.vulkanHandle) return;
    void *handle = navi3_buffer_create(dev.vulkanHandle, (uint64_t)length, 0);
    if (!handle) return;
    void *contents = navi3_buffer_contents(handle);
    if (contents) memcpy(contents, bytes, length);
    Navi3MetalBuffer *b = [[Navi3MetalBuffer alloc] initWithHandle:handle device:dev];
    if (!b) { navi3_buffer_destroy(handle); return; }
    [_transientBuffers addObject:b];
    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, b.handle, 0);
}
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, bufHandle(buffer), (uint64_t)offset); }
- (void)setBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)offset;(void)index; }
- (void)setBuffers:(const id<MTLBuffer> __nullable *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setBuffer:buffers?buffers[i]:nil offset:offsets?offsets[i]:0 atIndex:range.location+i]; }
- (void)setTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index { navi3_cmd_bind_texture(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, texHandle(texture)); }
- (void)setTextures:(const id<MTLTexture> __nullable *)textures withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setTexture:textures?textures[i]:nil atIndex:range.location+i]; }
- (void)setSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index { navi3_cmd_bind_sampler(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, samplerHandle(sampler)); }
- (void)setSamplerStates:(const id<MTLSamplerState> __nullable *)samplers withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setSamplerState:samplers?samplers[i]:nil atIndex:range.location+i]; }
- (void)setSamplerState:(id<MTLSamplerState>)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index { (void)lodMinClamp;(void)lodMaxClamp; [self setSamplerState:sampler atIndex:index]; }
- (void)setSamplerStates:(const id<MTLSamplerState> __nullable *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range { (void)lodMinClamps;(void)lodMaxClamps; [self setSamplerStates:samplers withRange:range]; }
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
    navi3_cmd_set_threadgroup_memory(_cb.handle, index, length);
}
- (void)setStageInRegion:(MTLRegion)region { (void)region; }
- (void)dispatchThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    if (!threadgroupsPerGrid.width || !threadgroupsPerGrid.height || !threadgroupsPerGrid.depth ||
        !threadsPerThreadgroup.width || !threadsPerThreadgroup.height || !threadsPerThreadgroup.depth ||
        threadgroupsPerGrid.width > UINT32_MAX || threadgroupsPerGrid.height > UINT32_MAX ||
        threadgroupsPerGrid.depth > UINT32_MAX || threadsPerThreadgroup.width > UINT32_MAX ||
        threadsPerThreadgroup.height > UINT32_MAX || threadsPerThreadgroup.depth > UINT32_MAX) return;
    navi3_cmd_dispatch(_cb.handle, (uint32_t)threadgroupsPerGrid.width, (uint32_t)threadgroupsPerGrid.height, (uint32_t)threadgroupsPerGrid.depth,
                       (uint32_t)threadsPerThreadgroup.width, (uint32_t)threadsPerThreadgroup.height, (uint32_t)threadsPerThreadgroup.depth);
}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)buffer indirectBufferOffset:(NSUInteger)offset threadsPerThreadgroup:(MTLSize)local {
    void *handle = bufHandle(buffer);
    if (!handle || offset % 4 || offset > buffer.length || buffer.length - offset < 12 ||
        !local.width || !local.height || !local.depth ||
        local.width > UINT32_MAX || local.height > UINT32_MAX || local.depth > UINT32_MAX) return;
    [_cb addCompletedHandler:^(id<MTLCommandBuffer> cb) { (void)cb; (void)buffer; }];
    navi3_cmd_dispatch_indirect_local(_cb.handle, handle, offset,
        (uint32_t)local.width, (uint32_t)local.height, (uint32_t)local.depth);
}
- (void)dispatchThreads:(MTLSize)threadsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    MTLSize groups = { navi3_group_count(threadsPerGrid.width, threadsPerThreadgroup.width),
                       navi3_group_count(threadsPerGrid.height, threadsPerThreadgroup.height),
                       navi3_group_count(threadsPerGrid.depth, threadsPerThreadgroup.depth) };
    [self dispatchThreadgroups:groups threadsPerThreadgroup:threadsPerThreadgroup];
}
- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource;(void)usage; }
- (void)useResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources;(void)count;(void)usage; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeaps:(const id<MTLHeap> __nonnull *)heaps count:(NSUInteger)count { (void)heaps;(void)count; }
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandBuffer withRange:(NSRange)executionRange {
    if (![indirectCommandBuffer isKindOfClass:[Navi3MetalIndirectCommandBuffer class]]) return;
    Navi3MetalIndirectCommandBuffer *icb = (Navi3MetalIndirectCommandBuffer *)indirectCommandBuffer;
    NSUInteger limit = [icb maxCommandCount];
    if (executionRange.location >= limit) return;
    NSUInteger end = executionRange.location + MIN(executionRange.length, limit - executionRange.location);
    for (NSUInteger i = executionRange.location; i < end; i++) {
        const Navi3ICBCommand *c = [icb commandAtIndex:i];
        if (!c) continue;
        if (c->type == Navi3ICBCommandDispatchThreadgroups || c->type == Navi3ICBCommandDispatchThreads) {
            for (uint32_t b = 0; b < c->kernelBufferCount && b < 31; b++) {
                if (c->kernelBufferHandle[b])
                    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_COMPUTE, b, (void *)(uintptr_t)c->kernelBufferHandle[b], c->kernelBufferOffset[b]);
            }
            if (c->computePipelineHandle) navi3_cmd_set_compute_pipeline(_cb.handle, (void *)(uintptr_t)c->computePipelineHandle);
            uint32_t gx = c->threadgroupsPerGrid[0], gy = c->threadgroupsPerGrid[1], gz = c->threadgroupsPerGrid[2];
            if (c->type == Navi3ICBCommandDispatchThreads) {
                gx = navi3_group_count(gx, c->threadsPerThreadgroup[0]);
                gy = navi3_group_count(gy, c->threadsPerThreadgroup[1]);
                gz = navi3_group_count(gz, c->threadsPerThreadgroup[2]);
            }
            if (!gx || !gy || !gz) continue;
            // These ICB dimensions are already known on the CPU.
            navi3_cmd_dispatch(_cb.handle, gx, gy, gz,
                c->threadsPerThreadgroup[0], c->threadsPerThreadgroup[1], c->threadsPerThreadgroup[2]);
        }
    }
}
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandbuffer indirectBuffer:(id<MTLBuffer>)indirectRangeBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset {
    if (![indirectCommandbuffer isKindOfClass:[Navi3MetalIndirectCommandBuffer class]]) return;
    if ([indirectRangeBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
        Navi3MetalBuffer *rangeBuf = (Navi3MetalBuffer *)indirectRangeBuffer;
        const uint8_t *base = (const uint8_t *)rangeBuf.contents;
        if (base) {
            typedef struct { uint32_t location; uint32_t length; } Range;
            if (indirectBufferOffset > rangeBuf.length ||
                rangeBuf.length - indirectBufferOffset < sizeof(Range)) return;
            Range r;
            memcpy(&r, base + indirectBufferOffset, sizeof(r));
            [self executeCommandsInBuffer:indirectCommandbuffer withRange:NSMakeRange(r.location, r.length)];
            return;
        }
    }
}
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope {
    if (scope) navi3_cmd_compute_barrier(_cb.handle);
}
- (void)memoryBarrierWithResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count {
    if (resources && count) navi3_cmd_compute_barrier(_cb.handle);
}
- (void)sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)sampleBuffer atSampleIndex:(NSUInteger)sampleIndex withBarrier:(BOOL)barrier { (void)sampleBuffer;(void)sampleIndex;(void)barrier; }
@end
