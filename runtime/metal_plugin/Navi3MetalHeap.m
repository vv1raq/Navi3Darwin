#import "Navi3MetalHeap.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalHeap {
    NSUInteger _used;
    NSMutableArray<id<MTLResource>> *_resources;
    NSString *_label;
    void *_handle;
}
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLHeapDescriptor *)descriptor {
    if ((self = [super init])) {
        _navi3Device = device;
        _descriptor = [descriptor copy];
        _size = descriptor.size;
        _used = 0;
        _resources = [NSMutableArray array];
        _label = nil;
        _handle = navi3_heap_create(device.vulkanHandle, (uint64_t)descriptor.size, (uint32_t)descriptor.storageMode);
    }
    return self;
}
- (void)dealloc {
    if (_handle) { navi3_heap_destroy(_handle); _handle = NULL; }
}
- (BOOL)trackAllocation:(NSUInteger)size {
    if (_handle) {
        uint64_t off = navi3_heap_alloc(_handle, (uint64_t)size, 256);
        if (off == UINT64_MAX) return NO;
        _used = (NSUInteger)navi3_heap_used(_handle);
        return YES;
    }
    if (_used + size > _size && _size != 0) return NO;
    _used += size;
    return YES;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return _label; }
- (void)setLabel:(NSString *)label { _label = [label copy]; }
- (MTLStorageMode)storageMode { return _descriptor.storageMode; }
- (MTLCPUCacheMode)cpuCacheMode { return _descriptor.cpuCacheMode; }
- (MTLHazardTrackingMode)hazardTrackingMode { return _descriptor.hazardTrackingMode; }
- (MTLResourceOptions)resourceOptions { return _descriptor.resourceOptions; }
- (MTLHeapType)type { return _descriptor.type; }
- (NSUInteger)currentAllocatedSize { return _used; }
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment {
    NSUInteger used = (_used + alignment - 1) / alignment * alignment;
    return _size > used ? _size - used : 0;
}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }

- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    if (![self trackAllocation:length]) return nil;
    id<MTLBuffer> b = [_navi3Device newBufferWithLength:length options:options];
    if (b) [_resources addObject:(id)b];
    else _used -= length;
    return b;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
    (void)offset;
    return [self newBufferWithLength:length options:options];
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options {
    id<MTLBuffer> b = [self newBufferWithLength:length options:options];
    if (b && pointer) memcpy([b contents], pointer, length);
    return b;
}

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc {
    MTLSizeAndAlign sa = [_navi3Device heapTextureSizeAndAlignWithDescriptor:desc];
    if (![self trackAllocation:sa.size]) return nil;
    id<MTLTexture> t = [_navi3Device newTextureWithDescriptor:desc];
    if (t) [_resources addObject:(id)t];
    else _used -= sa.size;
    return t;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset {
    (void)offset;
    return [self newTextureWithDescriptor:descriptor];
}
- (MTLResourceID)gpuResourceID { MTLResourceID rid = {0}; return rid; }

- (id<MTLAccelerationStructure>)newAccelerationStructureWithSize:(NSUInteger)size {
    (void)size; return nil; // Requires VK_KHR_acceleration_structure.
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor {
    (void)descriptor; return nil;
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithSize:(NSUInteger)size offset:(NSUInteger)offset {
    (void)size; (void)offset; return nil;
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor offset:(NSUInteger)offset {
    (void)descriptor; (void)offset; return nil;
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithSize:(NSUInteger)size resourceIndex:(NSUInteger)resourceIndex {
    (void)size; (void)resourceIndex; return nil;
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor resourceIndex:(NSUInteger)resourceIndex {
    (void)descriptor; (void)resourceIndex; return nil;
}
@end
