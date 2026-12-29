#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice, Navi3MetalCommandBuffer, Navi3MetalFunction, Navi3MetalRayTracingPipeline;

@interface Navi3MetalAccelerationStructure : NSObject <MTLAccelerationStructure>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
@property (nonatomic, assign, readonly) NSUInteger size;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device size:(NSUInteger)size handle:(void * _Nullable)handle;
@end

@class Navi3MetalRayTracingPipeline;

@interface Navi3MetalAccelerationStructureCommandEncoder : NSObject <MTLAccelerationStructureCommandEncoder>
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb;

/* Navi3 extension (not in Apple Metal): RT pipeline bind + dispatch.
 * SBT layout is manual: each region is {buffer, offset, stride}; size/count is passed for miss/hit/callable. */
- (void)setRayTracingPipelineState:(Navi3MetalRayTracingPipeline *)pipeline;
- (void)dispatchRaysWithRaygenBuffer:(nullable id<MTLBuffer>)raygenBuffer raygenOffset:(NSUInteger)raygenOffset raygenStride:(NSUInteger)raygenStride
                          missBuffer:(nullable id<MTLBuffer>)missBuffer missOffset:(NSUInteger)missOffset missStride:(NSUInteger)missStride missCount:(uint32_t)missCount
                           hitBuffer:(nullable id<MTLBuffer>)hitBuffer hitOffset:(NSUInteger)hitOffset hitStride:(NSUInteger)hitStride hitCount:(uint32_t)hitCount
                      callableBuffer:(nullable id<MTLBuffer>)callableBuffer callableOffset:(NSUInteger)callableOffset callableStride:(NSUInteger)callableStride callableCount:(uint32_t)callableCount
                               width:(uint32_t)width height:(uint32_t)height depth:(uint32_t)depth;
@end

@interface Navi3MetalVisibleFunctionTable : NSObject <MTLVisibleFunctionTable>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLVisibleFunctionTableDescriptor *)descriptor;
@end

@interface Navi3MetalIntersectionFunctionTable : NSObject <MTLIntersectionFunctionTable>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device descriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor;
@end

@interface Navi3MetalDevice (Navi3RayTracing)
/* Navi3 extension: create RT pipeline from compiled shader functions. */
- (nullable Navi3MetalRayTracingPipeline *)newRayTracingPipelineWithRaygenFunction:(Navi3MetalFunction *)raygen
                                                                       missFunction:(nullable Navi3MetalFunction *)miss
                                                                closestHitFunction:(nullable Navi3MetalFunction *)closestHit
                                                                   anyHitFunction:(nullable Navi3MetalFunction *)anyHit
                                                             intersectionFunction:(nullable Navi3MetalFunction *)intersection
                                                                  callableFunction:(nullable Navi3MetalFunction *)callable
                                                                 maxRecursionDepth:(uint32_t)maxRecursionDepth
                                                                             error:(NSError * _Nullable * _Nullable)error;
@end
NS_ASSUME_NONNULL_END
