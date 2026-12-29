#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalRenderPipeline : NSObject <MTLRenderPipelineState>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLRenderPipelineDescriptor *)descriptor;
@end

@interface Navi3MetalComputePipeline : NSObject <MTLComputePipelineState>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
@end

@interface Navi3MetalMeshPipeline : NSObject <MTLRenderPipelineState>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
@end

@interface Navi3MetalTilePipeline : NSObject <MTLRenderPipelineState>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
@end

@interface Navi3MetalRayTracingPipeline : NSObject
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
@end

@class Navi3MetalCommandBuffer;
@interface Navi3MetalTileCommandEncoder : NSObject
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb;
- (void)setTilePipelineState:(Navi3MetalTilePipeline *)pipeline;
- (void)dispatchTileGroups:(MTLSize)groups;
- (void)endEncoding;
@end
NS_ASSUME_NONNULL_END
