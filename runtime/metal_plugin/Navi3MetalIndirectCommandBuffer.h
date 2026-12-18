#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
typedef NS_ENUM(uint32_t, Navi3ICBCommandType) {
    Navi3ICBCommandNone = 0,
    Navi3ICBCommandDraw = 1,
    Navi3ICBCommandDrawIndexed = 2,
    Navi3ICBCommandDrawPatches = 3,
    Navi3ICBCommandDispatchThreadgroups = 4,
    Navi3ICBCommandDispatchThreads = 5,
};
typedef struct Navi3ICBCommand {
    Navi3ICBCommandType type;
    uint32_t primitive;
    uint32_t indexCount;
    uint32_t instanceCount;
    uint32_t vertexStart;
    uint32_t baseInstance;
    int32_t  baseVertex;
    uint32_t indexType;
    uint64_t indexBufferHandle;
    uint64_t indexBufferOffset;
    uint64_t vertexBufferHandle[31];
    uint64_t vertexBufferOffset[31];
    uint32_t vertexBufferCount;
    uint32_t threadgroupsPerGrid[3];
    uint32_t threadsPerThreadgroup[3];
    uint64_t computePipelineHandle;
    uint64_t kernelBufferHandle[31];
    uint64_t kernelBufferOffset[31];
    uint32_t kernelBufferCount;
} Navi3ICBCommand;

@interface Navi3MetalIndirectCommandBuffer : NSObject <MTLIndirectCommandBuffer>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) NSUInteger size;
@property (nonatomic, assign, readonly) MTLResourceOptions resourceOptions;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device
                    descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                maxCommandCount:(NSUInteger)maxCount
                       options:(MTLResourceOptions)options;
- (const Navi3ICBCommand *)commandAtIndex:(NSUInteger)index;
- (NSUInteger)maxCommandCount;
- (void)resetRange:(NSRange)range;
@end

@interface Navi3MetalIndirectRenderCommand : NSObject <MTLIndirectRenderCommand>
- (instancetype)initWithICB:(Navi3MetalIndirectCommandBuffer *)icb index:(NSUInteger)index;
@end
@interface Navi3MetalIndirectComputeCommand : NSObject <MTLIndirectComputeCommand>
- (instancetype)initWithICB:(Navi3MetalIndirectCommandBuffer *)icb index:(NSUInteger)index;
@end
NS_ASSUME_NONNULL_END
