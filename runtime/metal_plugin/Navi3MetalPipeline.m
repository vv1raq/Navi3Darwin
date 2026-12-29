#import "Navi3MetalPipeline.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalRenderPipeline { MTLRenderPipelineDescriptor *_desc; }
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLRenderPipelineDescriptor *)descriptor {
    if ((self=[super init])) { _handle=handle; _navi3Device=device; _desc=[descriptor copy]; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_render_pipeline_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return _desc.label; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 1024; }
- (BOOL)threadgroupSizeMatchesTileSize { return NO; }
- (NSUInteger)imageblockSampleLength { return 0; }
- (NSUInteger)imageblockMemoryLengthForDimensions:(MTLSize)imageblockDimensions { (void)imageblockDimensions; return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
- (NSUInteger)maxTotalThreadsPerObjectThreadgroup { return 0; }
- (NSUInteger)maxTotalThreadsPerMeshThreadgroup { return 0; }
- (NSUInteger)objectThreadExecutionWidth { return 0; }
- (NSUInteger)meshThreadExecutionWidth { return 0; }
- (NSUInteger)maxTotalThreadgroupsPerMeshGrid { return 0; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (id<MTLFunctionHandle>)functionHandleWithFunction:(id<MTLFunction>)function stage:(MTLRenderStages)stage { (void)function; (void)stage; return nil; }
- (id<MTLVisibleFunctionTable>)newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)descriptor stage:(MTLRenderStages)stage { (void)descriptor; (void)stage; return nil; }
- (id<MTLIntersectionFunctionTable>)newIntersectionFunctionTableWithDescriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor stage:(MTLRenderStages)stage { (void)descriptor; (void)stage; return nil; }
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithAdditionalBinaryFunctions:(MTLRenderPipelineFunctionsDescriptor *)additionalBinaryFunctions error:(NSError **)error { (void)additionalBinaryFunctions; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Not supported"}]; return nil; }
- (MTLShaderValidation)shaderValidation { return MTLShaderValidationDefault; }
@end

@implementation Navi3MetalComputePipeline
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle=handle; _navi3Device=device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_compute_pipeline_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return _handle ? navi3_compute_pipeline_max_threads(_handle) : 0; }
- (NSUInteger)threadExecutionWidth { return 64; }
- (NSUInteger)staticThreadgroupMemoryLength { return 0; }
- (NSUInteger)imageblockMemoryLengthForDimensions:(MTLSize)imageblockDimensions { (void)imageblockDimensions; return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (id<MTLFunctionHandle>)functionHandleWithFunction:(id<MTLFunction>)function { (void)function; return nil; }
- (id<MTLComputePipelineState>)newComputePipelineStateWithAdditionalBinaryFunctions:(NSArray<id<MTLFunction>> *)functions error:(NSError **)error { (void)functions; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Not supported"}]; return nil; }
- (id<MTLVisibleFunctionTable>)newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)descriptor { (void)descriptor; return nil; }
- (id<MTLIntersectionFunctionTable>)newIntersectionFunctionTableWithDescriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor { (void)descriptor; return nil; }
- (MTLShaderValidation)shaderValidation { return MTLShaderValidationDefault; }
@end

@implementation Navi3MetalMeshPipeline
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle=handle; _navi3Device=device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_mesh_pipeline_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 1024; }
- (BOOL)threadgroupSizeMatchesTileSize { return NO; }
- (NSUInteger)imageblockSampleLength { return 0; }
- (NSUInteger)imageblockMemoryLengthForDimensions:(MTLSize)imageblockDimensions { (void)imageblockDimensions; return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
- (NSUInteger)maxTotalThreadsPerObjectThreadgroup { return 1024; }
- (NSUInteger)maxTotalThreadsPerMeshThreadgroup { return 1024; }
- (NSUInteger)objectThreadExecutionWidth { return 32; }
- (NSUInteger)meshThreadExecutionWidth { return 32; }
- (NSUInteger)maxTotalThreadgroupsPerMeshGrid { return 65536; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (id<MTLFunctionHandle>)functionHandleWithFunction:(id<MTLFunction>)function stage:(MTLRenderStages)stage { (void)function; (void)stage; return nil; }
- (id<MTLVisibleFunctionTable>)newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)descriptor stage:(MTLRenderStages)stage { (void)descriptor; (void)stage; return nil; }
- (id<MTLIntersectionFunctionTable>)newIntersectionFunctionTableWithDescriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor stage:(MTLRenderStages)stage { (void)descriptor; (void)stage; return nil; }
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithAdditionalBinaryFunctions:(MTLRenderPipelineFunctionsDescriptor *)additionalBinaryFunctions error:(NSError **)error { (void)additionalBinaryFunctions; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Not supported"}]; return nil; }
- (MTLShaderValidation)shaderValidation { return MTLShaderValidationDefault; }
@end

@implementation Navi3MetalTilePipeline
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle=handle; _navi3Device=device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_tile_pipeline_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 1024; }
- (BOOL)threadgroupSizeMatchesTileSize { return NO; }
- (NSUInteger)imageblockSampleLength { return 0; }
- (NSUInteger)imageblockMemoryLengthForDimensions:(MTLSize)imageblockDimensions { (void)imageblockDimensions; return 0; }
- (BOOL)supportIndirectCommandBuffers { return NO; }
- (NSUInteger)maxTotalThreadsPerObjectThreadgroup { return 0; }
- (NSUInteger)maxTotalThreadsPerMeshThreadgroup { return 0; }
- (NSUInteger)objectThreadExecutionWidth { return 0; }
- (NSUInteger)meshThreadExecutionWidth { return 0; }
- (NSUInteger)maxTotalThreadgroupsPerMeshGrid { return 0; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
- (id<MTLFunctionHandle>)functionHandleWithFunction:(id<MTLFunction>)function stage:(MTLRenderStages)stage { (void)function; (void)stage; return nil; }
- (id<MTLVisibleFunctionTable>)newVisibleFunctionTableWithDescriptor:(MTLVisibleFunctionTableDescriptor *)descriptor stage:(MTLRenderStages)stage { (void)descriptor; (void)stage; return nil; }
- (id<MTLIntersectionFunctionTable>)newIntersectionFunctionTableWithDescriptor:(MTLIntersectionFunctionTableDescriptor *)descriptor stage:(MTLRenderStages)stage { (void)descriptor; (void)stage; return nil; }
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithAdditionalBinaryFunctions:(MTLRenderPipelineFunctionsDescriptor *)additionalBinaryFunctions error:(NSError **)error { (void)additionalBinaryFunctions; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Not supported"}]; return nil; }
- (MTLShaderValidation)shaderValidation { return MTLShaderValidationDefault; }
@end

@implementation Navi3MetalRayTracingPipeline
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle=handle; _navi3Device=device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_rt_pipeline_destroy(_handle); _handle=NULL; } }
@end

@implementation Navi3MetalTileCommandEncoder {
    Navi3MetalCommandBuffer *_cb;
    BOOL _ended;
}
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb {
    if ((self=[super init])) {
        _cb = cb;
        if (_cb && _cb.handle) navi3_cmd_begin_tile(_cb.handle);
    }
    return self;
}
- (void)setTilePipelineState:(Navi3MetalTilePipeline *)pipeline {
    if (!_cb || !_cb.handle || _ended) return;
    void *h = ([pipeline isKindOfClass:[Navi3MetalTilePipeline class]]) ? pipeline.handle : NULL;
    if (!h) { navi3_set_last_error("setTilePipelineState requires Navi3MetalTilePipeline"); return; }
    navi3_cmd_set_tile_pipeline(_cb.handle, h);
}
- (void)dispatchTileGroups:(MTLSize)groups {
    if (!_cb || !_cb.handle || _ended) return;
    navi3_cmd_dispatch_tile(_cb.handle, (uint32_t)groups.width, (uint32_t)groups.height, (uint32_t)groups.depth);
}
- (void)endEncoding {
    if (_ended) return;
    _ended = YES;
    if (_cb && _cb.handle) navi3_cmd_end_encoding(_cb.handle);
}
@end
