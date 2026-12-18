#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalHeap : NSObject <MTLHeap>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, strong, readonly) MTLHeapDescriptor *descriptor;
@property (nonatomic, assign, readonly) NSUInteger size;
@property (nonatomic, assign, readonly) NSUInteger usedSize;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLHeapDescriptor *)descriptor;
- (BOOL)trackAllocation:(NSUInteger)size;
@end
NS_ASSUME_NONNULL_END
