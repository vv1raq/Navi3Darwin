#import "Navi3MetalRayTracing.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalLibrary.h"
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
    if (!_cb || !_cb.handle) return;
    id<MTLAccelerationStructure> dst = destinationAccelerationStructure ? destinationAccelerationStructure : sourceAccelerationStructure;
    Navi3AccelerationStructureBuildInfo info;
    navi3_fill_blas_build_info(&info, descriptor, dst, scratchBuffer, scratchBufferOffset);
    if (!info.dst_as) {
        navi3_set_last_error("acceleration structure refit requires Navi3MetalAccelerationStructure destination");
        return;
    }
    /* Distinct refit command (VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR). */
    navi3_cmd_refit_acceleration_structure(_cb.handle, &info);
}

- (void)refitAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure descriptor:(MTLAccelerationStructureDescriptor *)descriptor destination:(id<MTLAccelerationStructure>)destinationAccelerationStructure scratchBuffer:(id<MTLBuffer>)scratchBuffer scratchBufferOffset:(NSUInteger)scratchBufferOffset options:(MTLAccelerationStructureRefitOptions)options {
    (void)options;
    [self refitAccelerationStructure:sourceAccelerationStructure descriptor:descriptor destination:destinationAccelerationStructure scratchBuffer:scratchBuffer scratchBufferOffset:scratchBufferOffset];
}

- (void)copyAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure toAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure {
    if (!_cb || !_cb.handle) return;
    void *src = ([sourceAccelerationStructure isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)sourceAccelerationStructure).handle : NULL;
    void *dst = ([destinationAccelerationStructure isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)destinationAccelerationStructure).handle : NULL;
    if (!src || !dst) { navi3_set_last_error("copyAccelerationStructure requires Navi3MetalAccelerationStructure src/dst"); return; }
    navi3_cmd_copy_acceleration_structure(_cb.handle, src, dst, 0);
}

- (void)writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)accelerationStructure toBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset {
    if (!_cb || !_cb.handle) return;
    void *src = ([accelerationStructure isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)accelerationStructure).handle : NULL;
    void *dstBuf = ([buffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)buffer).handle : NULL;
    if (!src || !dstBuf) { navi3_set_last_error("writeCompactedAccelerationStructureSize requires Navi3 AS and buffer"); return; }
    /* Default to uint32 size. */
    navi3_cmd_write_acceleration_structure_size(_cb.handle, src, dstBuf, (uint64_t)offset, 1);
}

- (void)writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)accelerationStructure toBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset sizeDataType:(MTLDataType)sizeDataType {
    if (!_cb || !_cb.handle) return;
    void *src = ([accelerationStructure isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)accelerationStructure).handle : NULL;
    void *dstBuf = ([buffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)buffer).handle : NULL;
    if (!src || !dstBuf) { navi3_set_last_error("writeCompactedAccelerationStructureSize requires Navi3 AS and buffer"); return; }
    /* Avoid SDK-specific MTLDataType enum names; 64-bit types map to 0, else 32-bit. */
    NSUInteger dt = (NSUInteger)sizeDataType;
    uint32_t t = (dt == 57 /*UInt64*/ || dt == 59 /*ULong*/ || dt == 53 /*Long*/) ? 0 : 1;
    navi3_cmd_write_acceleration_structure_size(_cb.handle, src, dstBuf, (uint64_t)offset, t);
}

- (void)copyAndCompactAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure toAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure {
    if (!_cb || !_cb.handle) return;
    void *src = ([sourceAccelerationStructure isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)sourceAccelerationStructure).handle : NULL;
    void *dst = ([destinationAccelerationStructure isKindOfClass:[Navi3MetalAccelerationStructure class]]) ? ((Navi3MetalAccelerationStructure*)destinationAccelerationStructure).handle : NULL;
    if (!src || !dst) { navi3_set_last_error("copyAndCompactAccelerationStructure requires Navi3MetalAccelerationStructure src/dst"); return; }
    navi3_cmd_copy_acceleration_structure(_cb.handle, src, dst, 1);
}

- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeaps:(const id<MTLHeap> __nonnull *)heaps count:(NSUInteger)count { (void)heaps; (void)count; }
- (void)sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)sampleBuffer atSampleIndex:(NSUInteger)sampleIndex withBarrier:(BOOL)barrier { (void)sampleBuffer; (void)sampleIndex; (void)barrier; }

#pragma mark - Navi3 RT dispatch extension

- (void)setRayTracingPipelineState:(Navi3MetalRayTracingPipeline *)pipeline {
    if (!_cb || !_cb.handle) return;
    void *h = ([pipeline isKindOfClass:[Navi3MetalRayTracingPipeline class]]) ? ((Navi3MetalRayTracingPipeline*)pipeline).handle : NULL;
    if (!h) { navi3_set_last_error("setRayTracingPipelineState requires Navi3MetalRayTracingPipeline"); return; }
    navi3_cmd_set_rt_pipeline(_cb.handle, h);
}

- (void)dispatchRaysWithRaygenBuffer:(nullable id<MTLBuffer>)raygenBuffer raygenOffset:(NSUInteger)raygenOffset raygenStride:(NSUInteger)raygenStride
                          missBuffer:(nullable id<MTLBuffer>)missBuffer missOffset:(NSUInteger)missOffset missStride:(NSUInteger)missStride missCount:(uint32_t)missCount
                           hitBuffer:(nullable id<MTLBuffer>)hitBuffer hitOffset:(NSUInteger)hitOffset hitStride:(NSUInteger)hitStride hitCount:(uint32_t)hitCount
                      callableBuffer:(nullable id<MTLBuffer>)callableBuffer callableOffset:(NSUInteger)callableOffset callableStride:(NSUInteger)callableStride callableCount:(uint32_t)callableCount
                               width:(uint32_t)width height:(uint32_t)height depth:(uint32_t)depth {
    if (!_cb || !_cb.handle) return;
    void *rg = ([raygenBuffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)raygenBuffer).handle : NULL;
    void *ms = ([missBuffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)missBuffer).handle : NULL;
    void *hg = ([hitBuffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)hitBuffer).handle : NULL;
    void *cg = ([callableBuffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)callableBuffer).handle : NULL;
    if (!rg) { navi3_set_last_error("dispatchRays requires a raygen SBT buffer"); return; }
    navi3_cmd_trace_rays(_cb.handle,
        rg, (uint64_t)raygenOffset, (uint64_t)raygenStride,
        ms, (uint64_t)missOffset, (uint64_t)missStride, missCount,
        hg, (uint64_t)hitOffset, (uint64_t)hitStride, hitCount,
        cg, (uint64_t)callableOffset, (uint64_t)callableStride, callableCount,
        width, height, depth);
}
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

@implementation Navi3MetalDevice (Navi3RayTracing)
- (nullable Navi3MetalRayTracingPipeline *)newRayTracingPipelineWithRaygenFunction:(Navi3MetalFunction *)raygen
                                                                       missFunction:(nullable Navi3MetalFunction *)miss
                                                                closestHitFunction:(nullable Navi3MetalFunction *)closestHit
                                                                   anyHitFunction:(nullable Navi3MetalFunction *)anyHit
                                                             intersectionFunction:(nullable Navi3MetalFunction *)intersection
                                                                  callableFunction:(nullable Navi3MetalFunction *)callable
                                                                 maxRecursionDepth:(uint32_t)maxRecursionDepth
                                                                             error:(NSError * _Nullable * _Nullable)error {
    if (!self.vulkanHandle || !raygen) {
        if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Ray tracing pipeline requires device and raygen function"}];
        return nil;
    }
    Navi3RayTracingPipelineDesc pd = {0};
    pd.raygen_shader = ([raygen isKindOfClass:[Navi3MetalFunction class]]) ? raygen.handle : NULL;
    pd.miss_shader = ([miss isKindOfClass:[Navi3MetalFunction class]]) ? miss.handle : NULL;
    pd.closest_hit_shader = ([closestHit isKindOfClass:[Navi3MetalFunction class]]) ? closestHit.handle : NULL;
    pd.any_hit_shader = ([anyHit isKindOfClass:[Navi3MetalFunction class]]) ? anyHit.handle : NULL;
    pd.intersection_shader = ([intersection isKindOfClass:[Navi3MetalFunction class]]) ? intersection.handle : NULL;
    pd.callable_shader = ([callable isKindOfClass:[Navi3MetalFunction class]]) ? callable.handle : NULL;
    pd.max_recursion_depth = maxRecursionDepth ? maxRecursionDepth : 1;
    char errbuf[1024] = {0};
    void *h = navi3_rt_pipeline_create(self.vulkanHandle, &pd, errbuf, sizeof(errbuf));
    if (!h) {
        if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:[NSString stringWithUTF8String:errbuf]}];
        return nil;
    }
    return [[Navi3MetalRayTracingPipeline alloc] initWithHandle:h device:self];
}
@end
