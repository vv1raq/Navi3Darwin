#import "Navi3MetalResidencySet.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalResidencySet {
    NSMutableArray<id<MTLAllocation>> *_allocations;
    void *_handle;
}
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLResidencySetDescriptor *)descriptor {
    if ((self=[super init])) {
        _navi3Device = device;
        _label = [descriptor.label copy] ?: @"";
        _allocations = [NSMutableArray array];
        _handle = navi3_residency_set_create(device.vulkanHandle);
    }
    return self;
}
- (void)dealloc { if (_handle) { navi3_residency_set_destroy(_handle); _handle = NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSArray<id<MTLAllocation>> *)allAllocations { return [_allocations copy]; }
- (uint64_t)allocatedSize { return 0; }
- (void)commit {
    // Real residency: pin tracked Vulkan allocations and ensure device memory is resident/visible.
    if (_handle) navi3_residency_set_commit(_handle);
}
- (void)requestResidency { if (_handle) navi3_residency_set_request(_handle); }
- (void)endResidency { if (_handle) navi3_residency_set_end(_handle); }
- (void)addAllocation:(id<MTLAllocation>)allocation {
    if (!allocation) return;
    [_allocations addObject:allocation];
    if (_handle) navi3_residency_set_add(_handle, (__bridge void *)allocation);
}
- (void)addAllocations:(const id<MTLAllocation> __nonnull *)allocations count:(NSUInteger)count {
    for (NSUInteger i=0;i<count;i++) [self addAllocation:allocations[i]];
}
- (void)removeAllocation:(id<MTLAllocation>)allocation {
    if (!allocation) return;
    [_allocations removeObject:allocation];
    if (_handle) navi3_residency_set_remove(_handle, (__bridge void *)allocation);
}
- (void)removeAllocations:(const id<MTLAllocation> __nonnull *)allocations count:(NSUInteger)count {
    for (NSUInteger i=0;i<count;i++) [self removeAllocation:allocations[i]];
}
- (void)removeAllAllocations {
    for (id<MTLAllocation> a in _allocations) { if (_handle) navi3_residency_set_remove(_handle, (__bridge void *)a); }
    [_allocations removeAllObjects];
}
@end
