#import "Navi3MetalRayTracing.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalAccelerationStructure
- (instancetype)initWithDevice:(Navi3MetalDevice *)device size:(NSUInteger)size {
    if ((self=[super init])) { _navi3Device=device; _size=size; }
    return self;
}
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

@implementation Navi3MetalAccelerationStructureCommandEncoder { Navi3MetalCommandBuffer *_cb; BOOL _ended; }
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb { if((self=[super init])) _cb=cb; return self; }
- (id<MTLDevice>)device { return (id)_cb.device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (void)endEncoding { _ended = YES; (void)_ended; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup { }
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (void)buildAccelerationStructure:(id<MTLAccelerationStructure>)accelerationStructure descriptor:(MTLAccelerationStructureDescriptor *)descriptor scratchBuffer:(id<MTLBuffer>)scratchBuffer scratchBufferOffset:(NSUInteger)scratchBufferOffset {
    (void)accelerationStructure; (void)descriptor; (void)scratchBuffer; (void)scratchBufferOffset;
    /* Real path not available: requires VK_KHR_acceleration_structure enabled on Vulkan device. */
    navi3_set_last_error("ray tracing acceleration-structure build is unsupported: VK_KHR_acceleration_structure is not enabled in this Vulkan backend");
}
- (void)refitAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure descriptor:(MTLAccelerationStructureDescriptor *)descriptor destinationAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure scratchBuffer:(id<MTLBuffer>)scratchBuffer scratchBufferOffset:(NSUInteger)scratchBufferOffset {
    (void)sourceAccelerationStructure; (void)descriptor; (void)destinationAccelerationStructure; (void)scratchBuffer; (void)scratchBufferOffset;
    navi3_set_last_error("ray tracing acceleration-structure refit is unsupported: VK_KHR_acceleration_structure is not enabled in this Vulkan backend");
}
- (void)copyAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure toAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure {
    (void)sourceAccelerationStructure; (void)destinationAccelerationStructure;
    navi3_set_last_error("ray tracing acceleration-structure copy is unsupported: VK_KHR_acceleration_structure is not enabled in this Vulkan backend");
}
- (void)writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)accelerationStructure toBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset {
    (void)accelerationStructure; (void)buffer; (void)offset;
    navi3_set_last_error("ray tracing compaction-size query is unsupported: VK_KHR_acceleration_structure is not enabled in this Vulkan backend");
}
- (void)writeCompactedAccelerationStructureSize:(id<MTLAccelerationStructure>)accelerationStructure toBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset sizeDataType:(MTLDataType)sizeDataType {
    (void)accelerationStructure; (void)buffer; (void)offset; (void)sizeDataType;
    navi3_set_last_error("ray tracing compaction-size query is unsupported: VK_KHR_acceleration_structure is not enabled in this Vulkan backend");
}
- (void)copyAndCompactAccelerationStructure:(id<MTLAccelerationStructure>)sourceAccelerationStructure toAccelerationStructure:(id<MTLAccelerationStructure>)destinationAccelerationStructure {
    (void)sourceAccelerationStructure; (void)destinationAccelerationStructure;
    navi3_set_last_error("ray tracing copy+compact is unsupported: VK_KHR_acceleration_structure is not enabled in this Vulkan backend");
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
