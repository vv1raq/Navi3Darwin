#import "Navi3MetalResidencySet.h"
#import "Navi3MetalDevice.h"

@implementation Navi3MetalResidencySet {
    NSMutableArray<id<MTLAllocation>> *_allocations;
}
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLResidencySetDescriptor *)descriptor {
    if ((self=[super init])) {
        _navi3Device = device;
        _label = [descriptor.label copy] ?: @"";
        _allocations = [NSMutableArray array];
    }
    return self;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSArray<id<MTLAllocation>> *)allAllocations { return [_allocations copy]; }
- (uint64_t)allocatedSize { return 0; }
- (void)commit { /* Vulkan-backed allocations are resident in this backend. */ }
- (void)requestResidency { }
- (void)endResidency { }
- (void)addAllocation:(id<MTLAllocation>)allocation { if (allocation) [_allocations addObject:allocation]; }
- (void)addAllocations:(const id<MTLAllocation> __nonnull *)allocations count:(NSUInteger)count {
    for (NSUInteger i=0;i<count;i++) if (allocations[i]) [_allocations addObject:allocations[i]];
}
- (void)removeAllocation:(id<MTLAllocation>)allocation { if (allocation) [_allocations removeObject:allocation]; }
- (void)removeAllocations:(const id<MTLAllocation> __nonnull *)allocations count:(NSUInteger)count {
    for (NSUInteger i=0;i<count;i++) if (allocations[i]) [_allocations removeObject:allocations[i]];
}
- (void)removeAllAllocations { [_allocations removeAllObjects]; }
@end
