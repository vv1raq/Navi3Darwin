#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice, Navi3MetalCommandBuffer;

@interface Navi3MetalAccelerationStructure : NSObject <MTLAccelerationStructure>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
@property (nonatomic, assign, readonly) NSUInteger size;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device size:(NSUInteger)size handle:(void * _Nullable)handle;
@end

@interface Navi3MetalAccelerationStructureCommandEncoder : NSObject <MTLAccelerationStructureCommandEncoder>
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb;
@end

@interface Navi3MetalVisibleFunctionTable : NSObject <MTLVisibleFunctionTable>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLVisibleFunctionTableDescriptor *)descriptor;
@end

@interface Navi3MetalIntersectionFunctionTable : NSObject <MTLIntersectionFunctionTable>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor;
@end
NS_ASSUME_NONNULL_END
