#import "Navi3MetalIndirectCommandBuffer.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalFFI.h"
#include <string.h>

static inline void *bufHandle(id<MTLBuffer> b) { return [b isKindOfClass:[Navi3MetalBuffer class]] ? ((Navi3MetalBuffer *)b).handle : NULL; }

@implementation Navi3MetalIndirectCommandBuffer {
    Navi3ICBCommand *_commands;
    NSUInteger _count;
    NSUInteger _size;
    MTLResourceOptions _resourceOptions;
}
@synthesize size = _size;
@synthesize resourceOptions = _resourceOptions;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device
                    descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                maxCommandCount:(NSUInteger)maxCount
                       options:(MTLResourceOptions)options {
    if ((self = [super init])) {
        _navi3Device = device;
        _count = maxCount;
        _commands = (Navi3ICBCommand *)calloc(maxCount ? maxCount : 1, sizeof(Navi3ICBCommand));
        _size = maxCount * sizeof(Navi3ICBCommand);
        _resourceOptions = options;
        (void)descriptor;
    }
    return self;
}
- (void)dealloc { if (_commands) { free(_commands); _commands = NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSUInteger)size { return _size; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (MTLResourceOptions)resourceOptions { return _resourceOptions; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }
- (NSUInteger)allocatedSize { return _size; }
- (id<MTLHeap>)heap { return nil; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable { }
- (NSUInteger)heapOffset { return 0; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (const Navi3ICBCommand *)commandAtIndex:(NSUInteger)index {
    if (!_commands || index >= _count) return NULL;
    return &_commands[index];
}
- (NSUInteger)maxCommandCount { return _count; }
- (void)resetRange:(NSRange)range {
    if (!_commands) return;
    NSUInteger end = MIN(range.location + range.length, _count);
    for (NSUInteger i = range.location; i < end; i++) memset(&_commands[i], 0, sizeof(Navi3ICBCommand));
}
- (id<MTLIndirectRenderCommand>)indirectRenderCommandAtIndex:(NSUInteger)commandIndex {
    if (commandIndex >= _count) return nil;
    return [[Navi3MetalIndirectRenderCommand alloc] initWithICB:self index:commandIndex];
}
- (id<MTLIndirectComputeCommand>)indirectComputeCommandAtIndex:(NSUInteger)commandIndex {
    if (commandIndex >= _count) return nil;
    return [[Navi3MetalIndirectComputeCommand alloc] initWithICB:self index:commandIndex];
}
@end

@implementation Navi3MetalIndirectRenderCommand {
    Navi3MetalIndirectCommandBuffer *_icb;
    NSUInteger _index;
}
- (instancetype)initWithICB:(Navi3MetalIndirectCommandBuffer *)icb index:(NSUInteger)index {
    if ((self=[super init])) { _icb = icb; _index = index; }
    return self;
}
- (Navi3ICBCommand *)cmd {
    // Const cast for encoding; ICB owns storage.
    return (Navi3ICBCommand *)[_icb commandAtIndex:_index];
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    Navi3ICBCommand *c = [self cmd]; if (!c || index >= 31) return;
    c->vertexBufferHandle[index] = (uint64_t)(uintptr_t)bufHandle(buffer);
    c->vertexBufferOffset[index] = (uint64_t)offset;
    if (index + 1 > c->vertexBufferCount) c->vertexBufferCount = (uint32_t)index + 1;
}
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    // Fragment bindings are applied at execution time by the encoder in our simplified model.
    (void)buffer; (void)offset; (void)index;
}
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType vertexStart:(NSUInteger)vertexStart vertexCount:(NSUInteger)vertexCount instanceCount:(NSUInteger)instanceCount baseInstance:(NSUInteger)baseInstance {
    Navi3ICBCommand *c = [self cmd]; if (!c) return;
    memset(c, 0, sizeof(*c));
    c->type = Navi3ICBCommandDraw;
    c->primitive = (uint32_t)primitiveType;
    c->vertexStart = (uint32_t)vertexStart;
    c->indexCount = (uint32_t)vertexCount; // reuse field for vertexCount
    c->instanceCount = (uint32_t)instanceCount;
    c->baseInstance = (uint32_t)baseInstance;
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType indexBuffer:(id<MTLBuffer>)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset instanceCount:(NSUInteger)instanceCount baseVertex:(NSInteger)baseVertex baseInstance:(NSUInteger)baseInstance {
    Navi3ICBCommand *c = [self cmd]; if (!c) return;
    memset(c, 0, sizeof(*c));
    c->type = Navi3ICBCommandDrawIndexed;
    c->primitive = (uint32_t)primitiveType;
    c->indexCount = (uint32_t)indexCount;
    c->indexType = (uint32_t)indexType;
    c->indexBufferHandle = (uint64_t)(uintptr_t)bufHandle(indexBuffer);
    c->indexBufferOffset = (uint64_t)indexBufferOffset;
    c->instanceCount = (uint32_t)instanceCount;
    c->baseVertex = (int32_t)baseVertex;
    c->baseInstance = (uint32_t)baseInstance;
}
- (void)drawPatches:(NSUInteger)patchCount patchStart:(NSUInteger)patchStart patchIndexBuffer:(id<MTLBuffer> _Nullable)patchIndexBuffer patchIndexBufferOffset:(NSUInteger)patchIndexBufferOffset instanceCount:(NSUInteger)instanceCount baseInstance:(NSUInteger)baseInstance tessellationFactorBuffer:(id<MTLBuffer>)tessellationFactorBuffer tessellationFactorBufferOffset:(NSUInteger)tessellationFactorBufferOffset tessellationFactorBufferInstanceStride:(NSUInteger)tessellationFactorBufferInstanceStride {
    (void)patchCount; (void)patchStart; (void)patchIndexBuffer; (void)patchIndexBufferOffset; (void)instanceCount; (void)baseInstance; (void)tessellationFactorBuffer; (void)tessellationFactorBufferOffset; (void)tessellationFactorBufferInstanceStride;
    Navi3ICBCommand *c = [self cmd]; if (!c) return; memset(c,0,sizeof(*c)); c->type = Navi3ICBCommandDrawPatches;
}
- (void)drawIndexedPatches:(NSUInteger)patchCount patchStart:(NSUInteger)patchStart patchIndexBuffer:(id<MTLBuffer> _Nullable)patchIndexBuffer patchIndexBufferOffset:(NSUInteger)patchIndexBufferOffset controlPointIndexBuffer:(id<MTLBuffer>)controlPointIndexBuffer controlPointIndexBufferOffset:(NSUInteger)controlPointIndexBufferOffset instanceCount:(NSUInteger)instanceCount baseInstance:(NSUInteger)baseInstance tessellationFactorBuffer:(id<MTLBuffer>)tessellationFactorBuffer tessellationFactorBufferOffset:(NSUInteger)tessellationFactorBufferOffset tessellationFactorBufferInstanceStride:(NSUInteger)tessellationFactorBufferInstanceStride {
    (void)patchCount; (void)patchStart; (void)patchIndexBuffer; (void)patchIndexBufferOffset; (void)controlPointIndexBuffer; (void)controlPointIndexBufferOffset; (void)instanceCount; (void)baseInstance; (void)tessellationFactorBuffer; (void)tessellationFactorBufferOffset; (void)tessellationFactorBufferInstanceStride;
    Navi3ICBCommand *c = [self cmd]; if (!c) return; memset(c,0,sizeof(*c)); c->type = Navi3ICBCommandDrawPatches;
}
- (void)reset { Navi3ICBCommand *c = [self cmd]; if (c) memset(c,0,sizeof(*c)); }
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState { (void)pipelineState; /* pipeline is bound by encoder in this simplified model */ }
- (void)setBarrier { /* no-op */ }
@end

@implementation Navi3MetalIndirectComputeCommand {
    Navi3MetalIndirectCommandBuffer *_icb;
    NSUInteger _index;
}
- (instancetype)initWithICB:(Navi3MetalIndirectCommandBuffer *)icb index:(NSUInteger)index {
    if ((self=[super init])) { _icb = icb; _index = index; }
    return self;
}
- (Navi3ICBCommand *)cmd { return (Navi3ICBCommand *)[_icb commandAtIndex:_index]; }
- (void)setComputePipelineState:(id<MTLComputePipelineState>)pipelineState {
    Navi3ICBCommand *c = [self cmd]; if (!c) return;
    c->computePipelineHandle = (uint64_t)(uintptr_t)([pipelineState isKindOfClass:[Navi3MetalComputePipeline class]] ? ((Navi3MetalComputePipeline*)pipelineState).handle : NULL);
}
- (void)setKernelBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    Navi3ICBCommand *c = [self cmd]; if (!c || index >= 31) return;
    c->kernelBufferHandle[index] = (uint64_t)(uintptr_t)bufHandle(buffer);
    c->kernelBufferOffset[index] = (uint64_t)offset;
    if (index + 1 > c->kernelBufferCount) c->kernelBufferCount = (uint32_t)index + 1;
}
- (void)concurrentDispatchThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    Navi3ICBCommand *c = [self cmd]; if (!c) return;
    memset(c, 0, sizeof(*c));
    c->type = Navi3ICBCommandDispatchThreadgroups;
    c->threadgroupsPerGrid[0] = (uint32_t)threadgroupsPerGrid.width;
    c->threadgroupsPerGrid[1] = (uint32_t)threadgroupsPerGrid.height;
    c->threadgroupsPerGrid[2] = (uint32_t)threadgroupsPerGrid.depth;
    c->threadsPerThreadgroup[0] = (uint32_t)threadsPerThreadgroup.width;
    c->threadsPerThreadgroup[1] = (uint32_t)threadsPerThreadgroup.height;
    c->threadsPerThreadgroup[2] = (uint32_t)threadsPerThreadgroup.depth;
}
- (void)concurrentDispatchThreads:(MTLSize)threadsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup {
    Navi3ICBCommand *c = [self cmd]; if (!c) return;
    memset(c, 0, sizeof(*c));
    c->type = Navi3ICBCommandDispatchThreads;
    c->threadgroupsPerGrid[0] = (uint32_t)threadsPerGrid.width;
    c->threadgroupsPerGrid[1] = (uint32_t)threadsPerGrid.height;
    c->threadgroupsPerGrid[2] = (uint32_t)threadsPerGrid.depth;
    c->threadsPerThreadgroup[0] = (uint32_t)threadsPerThreadgroup.width;
    c->threadsPerThreadgroup[1] = (uint32_t)threadsPerThreadgroup.height;
    c->threadsPerThreadgroup[2] = (uint32_t)threadsPerThreadgroup.depth;
}
- (void)setBarrier { }
- (void)reset { Navi3ICBCommand *c = [self cmd]; if (c) memset(c,0,sizeof(*c)); }
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index { (void)length; (void)index; }
- (void)setStageInRegion:(MTLRegion)region { (void)region; }
@end
