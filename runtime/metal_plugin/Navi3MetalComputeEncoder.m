#import "Navi3MetalComputeEncoder.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalSampler.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalFFI.h"

static inline void *bufHandle(id<MTLBuffer> b) { return [b isKindOfClass:[Navi3MetalBuffer class]] ? ((Navi3MetalBuffer *)b).handle : NULL; }
static inline void *texHandle(id<MTLTexture> t) { return [t isKindOfClass:[Navi3MetalTexture class]] ? ((Navi3MetalTexture *)t).handle : NULL; }
static inline void *samplerHandle(id<MTLSamplerState> s) { return [s isKindOfClass:[Navi3MetalSampler class]] ? ((Navi3MetalSampler *)s).handle : NULL; }

@implementation Navi3MetalComputeEncoder {
    Navi3MetalCommandBuffer *_cb;
    Navi3MetalComputePipeline *_pipeline;
    BOOL _ended;
}
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb { if((self=[super init])) { _cb=cb; } return self; }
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
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index { (void)bytes;(void)length;(void)index; }
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, bufHandle(buffer), (uint64_t)offset); }
- (void)setBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)offset;(void)index; }
- (void)setBuffers:(const id<MTLBuffer> __nullable *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setBuffer:buffers?buffers[i]:nil offset:offsets?offsets[i]:0 atIndex:range.location+i]; }
- (void)setTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index { navi3_cmd_bind_texture(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, texHandle(texture)); }
- (void)setTextures:(const id<MTLTexture> __nullable *)textures withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setTexture:textures?textures[i]:nil atIndex:range.location+i]; }
- (void)setSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index { navi3_cmd_bind_sampler(_cb.handle, NAVI3_STAGE_COMPUTE, (uint32_t)index, samplerHandle(sampler)); }
- (void)setSamplerStates:(const id<MTLSamplerState> __nullable *)samplers withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setSamplerState:samplers?samplers[i]:nil atIndex:range.location+i]; }
- (void)setSamplerState:(id<MTLSamplerState>)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index { (void)lodMinClamp;(void)lodMaxClamp; [self setSamplerState:sampler atIndex:index]; }
- (void)setSamplerStates:(const id<MTLSamplerState> __nullable *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range { (void)lodMinClamps;(void)lodMaxClamps; [self setSamplerStates:samplers withRange:range]; }
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index { (void)length; (void)index; }
- (void)setStageInRegion:(MTLRegion)region { (void)region; }
- (void)dispatchThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    navi3_cmd_dispatch(_cb.handle, (uint32_t)threadgroupsPerGrid.width, (uint32_t)threadgroupsPerGrid.height, (uint32_t)threadgroupsPerGrid.depth,
                       (uint32_t)threadsPerThreadgroup.width, (uint32_t)threadsPerThreadgroup.height, (uint32_t)threadsPerThreadgroup.depth);
}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup { (void)indirectBuffer;(void)indirectBufferOffset;(void)threadsPerThreadgroup; }
- (void)dispatchThreads:(MTLSize)threadsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    MTLSize groups = { (threadsPerGrid.width + threadsPerThreadgroup.width - 1)/threadsPerThreadgroup.width,
                       (threadsPerGrid.height + threadsPerThreadgroup.height - 1)/threadsPerThreadgroup.height,
                       (threadsPerGrid.depth + threadsPerThreadgroup.depth - 1)/threadsPerThreadgroup.depth };
    [self dispatchThreadgroups:groups threadsPerThreadgroup:threadsPerThreadgroup];
}
- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource;(void)usage; }
- (void)useResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources;(void)count;(void)usage; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeaps:(const id<MTLHeap> __nonnull *)heaps count:(NSUInteger)count { (void)heaps;(void)count; }
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandBuffer withRange:(NSRange)executionRange { (void)indirectCommandBuffer;(void)executionRange; }
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandbuffer indirectBuffer:(id<MTLBuffer>)indirectRangeBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset { (void)indirectCommandbuffer;(void)indirectRangeBuffer;(void)indirectBufferOffset; }
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope { (void)scope; }
- (void)memoryBarrierWithResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count { (void)resources;(void)count; }
- (void)sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)sampleBuffer atSampleIndex:(NSUInteger)sampleIndex withBarrier:(BOOL)barrier { (void)sampleBuffer;(void)sampleIndex;(void)barrier; }
@end
