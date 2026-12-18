#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
// MTLResidencySet is available on newer macOS SDKs; conform dynamically.
@interface Navi3MetalResidencySet : NSObject
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, copy, readonly) NSString *label;
@property (nonatomic, readonly) NSArray<id<MTLAllocation>> *allAllocations;
@property (nonatomic, readonly) uint64_t allocatedSize;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLResidencySetDescriptor *)descriptor;
- (void)commit;
- (void)requestResidency;
- (void)endResidency;
- (void)addAllocation:(id<MTLAllocation>)allocation;
- (void)addAllocations:(const id<MTLAllocation> __nonnull *)allocations count:(NSUInteger)count;
- (void)removeAllocation:(id<MTLAllocation>)allocation;
- (void)removeAllocations:(const id<MTLAllocation> __nonnull *)allocations count:(NSUInteger)count;
- (void)removeAllAllocations;
@end
NS_ASSUME_NONNULL_END
