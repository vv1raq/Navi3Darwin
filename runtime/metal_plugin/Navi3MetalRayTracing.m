#import "Navi3MetalRayTracing.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalAccelerationStructure
- (instancetype)initWithDevice:(Navi3MetalDevice *)device size:(NSUInteger)size handle:(void *)handle {
    if ((self=[super init])) { _navi3Device=device; _size=size; _handle=handle; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_acceleration_structure_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (MTLStorageMode)storageMode { return MTLStorageModePrivate; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (MTLResourceOptions)resourceOptions { return MTLResourceStorageModePrivate; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }
- (NSUInteger)allocatedSize { return _size; }
- (id<MTLHeap>)heap { return nil; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable { }
@end

@implementation Navi3MetalAccelerationStructureCommandEncoder {
    Navi3MetalCommandBuffer *_cb;
    BOOL _ended;
}
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb {
    if((self=[super init])) {
        _cb = cb;
        if (_cb && _cb.handle) navi3_cmd_begin_ray_tracing(_cb.handle);
    }
    return self;
}
- (id<MTLDevice>)device { return (id)_cb.device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (void)endEncoding {
    if (_ended) return;
    _ended = YES;
    if (_cb && _cb.handle) navi3_cmd_end_encoding(_cb.handle);
}
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup { }
- (void)insertDebugSignpost:(NSString *)string { (void)string; }

static void navi3_fill_blas_build_info(Navi3AccelerationStructureBuildInfo *info,
                                       MTLAccelerationStructureDescriptor *descriptor,
                                       id<MTLAccelerationStructure> dst,
                                       id<MTLBuffer> scratchBuffer,
                                       NSUInteger scratchBufferOffset)
{
    memset(info, 0, sizeof(*info));
    info->kind = 0;
    info->dst_as = ([dst isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)dst).handle : NULL;
    if ([scratchBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
        info->scratch_buffer = ((Navi3MetalBuffer*)scratchBuffer).handle;
        info->scratch_offset = (uint64_t)scratchBufferOffset;
    }
    if ([descriptor isKindOfClass:[MTLPrimitiveAccelerationStructureDescriptor class]]) {
        MTLPrimitiveAccelerationStructureDescriptor *d = (MTLPrimitiveAccelerationStructureDescriptor*)descriptor;
        MTLAccelerationStructureGeometryDescriptor *g0 = d.geometryDescriptors.firstObject;
        if ([g0 isKindOfClass:[MTLAccelerationStructureTriangleGeometryDescriptor class]]) {
            MTLAccelerationStructureTriangleGeometryDescriptor *tg = (MTLAccelerationStructureTriangleGeometryDescriptor*)g0;
            NSUInteger triCount = tg.triangleCount;
            if ([tg.vertexBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
                info->vertex_buffer = ((Navi3MetalBuffer*)tg.vertexBuffer).handle;
                info->vertex_offset = (uint64_t)tg.vertexBufferOffset;
                info->vertex_stride = tg.vertexStride ? (uint64_t)tg.vertexStride : 12;
                /* MTLAccelerationStructureTriangleGeometryDescriptor does not expose vertexCount; use conservative bound. */
                info->vertex_count = (uint32_t)(triCount * 3);
                info->vertex_format = 0;
            }
            if ([tg.indexBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
                info->index_buffer = ((Navi3MetalBuffer*)tg.indexBuffer).handle;
                info->index_offset = (uint64_t)tg.indexBufferOffset;
                info->index_count = (uint32_t)(triCount * 3);
                info->index_type = (tg.indexType == MTLIndexTypeUInt16) ? 1 : 2;
            }
            if ([tg.transformationMatrixBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
                info->transform_buffer = ((Navi3MetalBuffer*)tg.transformationMatrixBuffer).handle;
                info->transform_offset = (uint64_t)tg.transformationMatrixBufferOffset;
            }
        }
    } else if ([descriptor isKindOfClass:[MTLInstanceAccelerationStructureDescriptor class]]) {
        MTLInstanceAccelerationStructureDescriptor *d = (MTLInstanceAccelerationStructureDescriptor*)descriptor;
        info->kind = 1;
        if ([d.instanceDescriptorBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
            info->instances_buffer = ((Navi3MetalBuffer*)d.instanceDescriptorBuffer).handle;
            info->instances_offset = (uint64_t)d.instanceDescriptorBufferOffset;
            info->instance_count = (uint32_t)d.instanceCount;
        }
    }
}

- (void)buildAccelerationStructure:(id<MTLAccelerationStructure>)accelerationStructure descriptor:(MTLAccelerationStructureDescriptor *)descriptor scratchBuffer:(id<MTLBuffer>)scratchBuffer scratchBufferOffset:(NSUInteger)scratchBufferOffset {
    if (!_cb || !_cb.handle) return;
    Navi3AccelerationStructureBuildInfo info;
    navi3_fill_blas_build_info(&info, descriptor, accelerationStructure, scratchBuffer, scratchBufferOffset);
    if (!info.dst_as) {
        navi3_set_last_error("acceleration structure build requires Navi3MetalAccelerationStructure destination");
        return;
    }
    navi3_cmd_build_acceleration_structure(_cb.handle, &info);
}

- (void)refitAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure descriptor:(MTLAccelerationStructureDescriptor *)descriptor destination:(id<MTLAccelerationStructure>)destinationAccelerationStructure scratchBuffer:(id<MTLBuffer>)scratchBuffer scratchBufferOffset:(NSUInteger)scratchBufferOffset {
    /* Refit not yet implemented as a distinct Vulkan refit path; fallback to rebuild into destination. */
    id<MTLAccelerationStructure> dst = destinationAccelerationStructure ? destinationAccelerationStructure : sourceAccelerationStructure;
    [self buildAccelerationStructure:dst descriptor:descriptor scratchBuffer:scratchBuffer scratchBufferOffset:scratchBufferOffset];
}

- (void)refitAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure descriptor:(MTLAccelerationStructureDescriptor *)descriptor destination:(id<MTLAccelerationStructure>)destinationAccelerationStructure scratchBuffer:(id<MTLBuffer>)scratchBuffer scratchBufferOffset:(NSUInteger)scratchBufferOffset options:(MTLAccelerationStructureRefitOptions)options {
    (void)options;
    [self refitAccelerationStructure:sourceAccelerationStructure descriptor:descriptor destination:destinationAccelerationStructure scratchBuffer:scratchBuffer scratchBufferOffset:scratchBufferOffset];
}

- (void)copyAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure toAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure {
    (void)sourceAccelerationStructure; (void)destinationAccelerationStructure;
    navi3_set_last_error("acceleration structure copy not yet wired through Navi3 command FFI");
}

- (void)writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)accelerationStructure toBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset {
    (void)accelerationStructure; (void)buffer; (void)offset;
    navi3_set_last_error("acceleration structure compaction size query not yet wired through Navi3 command FFI");
}

- (void)writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)accelerationStructure toBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset sizeDataType:(MTLDataType)sizeDataType {
    (void)sizeDataType;
    [self writeCompactedAccelerationStructureSize:accelerationStructure toBuffer:buffer offset:offset];
}

- (void)copyAndCompactAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure toAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure {
    (void)sourceAccelerationStructure; (void)destinationAccelerationStructure;
    navi3_set_last_error("acceleration structure compaction not yet wired through Navi3 command FFI");
}

- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeaps:(const id<MTLHeap> __nonnull *)heaps count:(NSUInteger)count { (void)heaps; (void)count; }
- (void)sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)sampleBuffer atSampleIndex:(NSUInteger)sampleIndex withBarrier:(BOOL)barrier { (void)sampleBuffer; (void)sampleIndex; (void)barrier; }
@end

@implementation Navi3MetalVisibleFunctionTable
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLVisibleFunctionTableDescriptor *)descriptor {
    if ((self=[super init])) { _navi3Device=device; (void)descriptor; }
    return self;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (void)setFunction:(id<MTLFunctionHandle>)function atIndex:(NSUInteger)index { (void)function; (void)index; }
- (void)setFunctions:(const id<MTLFunctionHandle> __nullable *)functions withRange:(NSRange)range { (void)functions; (void)range; }
@end

@implementation Navi3MetalIntersectionFunctionTable
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor {
    if ((self=[super init])) { _navi3Device=device; (void)descriptor; }
    return self;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)buffer; (void)offset; (void)index; }
- (void)setBuffers:(const id<MTLBuffer> __nullable *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range { (void)buffers; (void)offsets; (void)range; }
- (void)setFunction:(id<MTLFunctionHandle>)function atIndex:(NSUInteger)index { (void)function; (void)index; }
- (void)setFunctions:(const id<MTLFunctionHandle> __nullable *)functions withRange:(NSRange)range { (void)functions; (void)range; }
- (void)setOpaqueTriangleIntersectionFunctionWithSignature:(MTLIntersectionFunctionSignature)signature atIndex:(NSUInteger)index { (void)signature; (void)index; }
- (void)setOpaqueTriangleIntersectionFunctionWithSignature:(MTLIntersectionFunctionSignature)signature withRange:(NSRange)range { (void)signature; (void)range; }
- (void)setOpaqueCurveIntersectionFunctionWithSignature:(MTLIntersectionFunctionSignature)signature atIndex:(NSUInteger)index { (void)signature; (void)index; }
- (void)setOpaqueCurveIntersectionFunctionWithSignature:(MTLIntersectionFunctionSignature)signature withRange:(NSRange)range { (void)signature; (void)range; }
- (void)setVisibleFunctionTable:(id<MTLVisibleFunctionTable>)functionTable atBufferIndex:(NSUInteger)bufferIndex { (void)functionTable; (void)bufferIndex; }
@end
