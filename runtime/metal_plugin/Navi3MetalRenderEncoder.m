// Navi3MetalRenderEncoder.m
// Records render commands into a list; the list is flushed on endEncoding.
// Real Vulkan translation happens once RADV exposes a VkCommandBuffer.

#import "Navi3MetalRenderEncoder.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"

@implementation Navi3MetalRenderEncoder {
    NSMutableArray<NSDictionary *> *_draws;
    BOOL _ended;
}

- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb
                             descriptor:(MTLRenderPassDescriptor *)desc {
    self = [super init];
    if (self) {
        _commandBuffer = cb;
        _draws = [NSMutableArray array];
        _ended = NO;
        _drawCount = 0;
    }
    return self;
}

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState {
    // TODO: bind VkPipeline once pipeline state is real.
}

- (void)setVertexBuffer:(nullable id<MTLBuffer>)buffer
                 offset:(NSUInteger)offset
                atIndex:(NSUInteger)index {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"type"] = @"vertex_buffer";
    d[@"buffer"] = buffer ?: [NSNull null];
    d[@"offset"] = @(offset);
    d[@"index"] = @(index);
    [_draws addObject:d];
}

- (void)setFragmentBuffer:(nullable id<MTLBuffer>)buffer
                   offset:(NSUInteger)offset
                  atIndex:(NSUInteger)index {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"type"] = @"fragment_buffer";
    d[@"buffer"] = buffer ?: [NSNull null];
    d[@"offset"] = @(offset);
    d[@"index"] = @(index);
    [_draws addObject:d];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"type"] = @"draw";
    d[@"primitive"] = @(primitiveType);
    d[@"start"] = @(vertexStart);
    d[@"count"] = @(vertexCount);
    [_draws addObject:d];
    _drawCount++;
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"type"] = @"draw_indexed";
    d[@"primitive"] = @(primitiveType);
    d[@"indexCount"] = @(indexCount);
    d[@"indexType"] = @(indexType);
    d[@"indexBuffer"] = indexBuffer;
    d[@"indexBufferOffset"] = @(indexBufferOffset);
    [_draws addObject:d];
    _drawCount++;
}

- (void)endEncoding {
    if (_ended) {
        return;
    }
    _ended = YES;
    // Hand recorded commands back to the command buffer for later flush.
    [self.commandBuffer recordEncoderCommands:_draws];
}

// --- Unsupported setters: accept and ignore for bring-up ---

- (void)setViewport:(MTLViewport)viewport { /* TODO */ }
- (void)setScissorRect:(MTLScissorRect)rect { /* TODO */ }
- (void)setCullMode:(MTLCullMode)mode { /* TODO */ }
- (void)setFrontFacingWinding:(MTLWinding)winding { /* TODO */ }
- (void)setDepthStencilState:(nullable id<MTLDepthStencilState>)state { /* TODO */ }
- (void)setVertexBytes:(const void *)bytes
                length:(NSUInteger)length
               atIndex:(NSUInteger)index { /* TODO */ }
- (void)setFragmentBytes:(const void *)bytes
                  length:(NSUInteger)length
                 atIndex:(NSUInteger)index { /* TODO */ }
- (void)setFragmentTexture:(nullable id<MTLTexture>)texture
                   atIndex:(NSUInteger)index { /* TODO */ }
- (void)setVertexTexture:(nullable id<MTLTexture>)texture
                 atIndex:(NSUInteger)index { /* TODO */ }

@end
