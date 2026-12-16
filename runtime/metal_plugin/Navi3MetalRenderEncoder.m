// Navi3MetalRenderEncoder.m
//
// Records render state and draw calls in submission order. The list is handed
// to the command buffer on endEncoding. Translation to Vulkan/PM4 is not
// implemented yet, so the command buffer reports an error if the list is
// non-empty.

#import "Navi3MetalRenderEncoder.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"

@implementation Navi3MetalRenderEncoder {
    NSMutableArray<NSDictionary *> *_commands;
    BOOL _ended;
}

- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb
                             descriptor:(MTLRenderPassDescriptor *)desc {
    self = [super init];
    if (self) {
        _commandBuffer = cb;
        _commands = [NSMutableArray array];
        _ended = NO;
        _drawCount = 0;
        if (desc != nil) {
            [_commands addObject:@{@"type": @"render_pass", @"descriptor": desc}];
        }
    }
    return self;
}

- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState {
    [_commands addObject:@{
        @"type": @"pipeline",
        @"state": pipelineState ?: [NSNull null],
    }];
}

- (void)setViewport:(MTLViewport)viewport {
    [_commands addObject:@{
        @"type": @"viewport",
        @"originX": @(viewport.originX),
        @"originY": @(viewport.originY),
        @"width": @(viewport.width),
        @"height": @(viewport.height),
        @"znear": @(viewport.znear),
        @"zfar": @(viewport.zfar),
    }];
}

- (void)setScissorRect:(MTLScissorRect)rect {
    [_commands addObject:@{
        @"type": @"scissor",
        @"x": @(rect.x),
        @"y": @(rect.y),
        @"width": @(rect.width),
        @"height": @(rect.height),
    }];
}

- (void)setCullMode:(MTLCullMode)mode {
    [_commands addObject:@{@"type": @"cull_mode", @"mode": @(mode)}];
}

- (void)setFrontFacingWinding:(MTLWinding)winding {
    [_commands addObject:@{@"type": @"front_facing", @"winding": @(winding)}];
}

- (void)setDepthStencilState:(nullable id<MTLDepthStencilState>)state {
    [_commands addObject:@{
        @"type": @"depth_stencil",
        @"state": state ?: [NSNull null],
    }];
}

- (void)setVertexBuffer:(nullable id<MTLBuffer>)buffer
                 offset:(NSUInteger)offset
                atIndex:(NSUInteger)index {
    [_commands addObject:@{
        @"type": @"vertex_buffer",
        @"buffer": buffer ?: [NSNull null],
        @"offset": @(offset),
        @"index": @(index),
    }];
}

- (void)setFragmentBuffer:(nullable id<MTLBuffer>)buffer
                   offset:(NSUInteger)offset
                  atIndex:(NSUInteger)index {
    [_commands addObject:@{
        @"type": @"fragment_buffer",
        @"buffer": buffer ?: [NSNull null],
        @"offset": @(offset),
        @"index": @(index),
    }];
}

- (void)setVertexBytes:(const void *)bytes
                length:(NSUInteger)length
               atIndex:(NSUInteger)index {
    if (bytes == NULL || length == 0) {
        return;
    }
    [_commands addObject:@{
        @"type": @"vertex_bytes",
        @"bytes": [NSData dataWithBytes:bytes length:length],
        @"index": @(index),
    }];
}

- (void)setFragmentBytes:(const void *)bytes
                  length:(NSUInteger)length
                 atIndex:(NSUInteger)index {
    if (bytes == NULL || length == 0) {
        return;
    }
    [_commands addObject:@{
        @"type": @"fragment_bytes",
        @"bytes": [NSData dataWithBytes:bytes length:length],
        @"index": @(index),
    }];
}

- (void)setVertexTexture:(nullable id<MTLTexture>)texture
                 atIndex:(NSUInteger)index {
    [_commands addObject:@{
        @"type": @"vertex_texture",
        @"texture": texture ?: [NSNull null],
        @"index": @(index),
    }];
}

- (void)setFragmentTexture:(nullable id<MTLTexture>)texture
                   atIndex:(NSUInteger)index {
    [_commands addObject:@{
        @"type": @"fragment_texture",
        @"texture": texture ?: [NSNull null],
        @"index": @(index),
    }];
}

- (void)drawPrimitives:(MTLPrimitiveType)primitiveType
           vertexStart:(NSUInteger)vertexStart
           vertexCount:(NSUInteger)vertexCount {
    [_commands addObject:@{
        @"type": @"draw",
        @"primitive": @(primitiveType),
        @"start": @(vertexStart),
        @"count": @(vertexCount),
    }];
    _drawCount++;
}

- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType
                   indexCount:(NSUInteger)indexCount
                    indexType:(MTLIndexType)indexType
                  indexBuffer:(id<MTLBuffer>)indexBuffer
            indexBufferOffset:(NSUInteger)indexBufferOffset {
    [_commands addObject:@{
        @"type": @"draw_indexed",
        @"primitive": @(primitiveType),
        @"indexCount": @(indexCount),
        @"indexType": @(indexType),
        @"indexBuffer": indexBuffer ?: [NSNull null],
        @"indexBufferOffset": @(indexBufferOffset),
    }];
    _drawCount++;
}

- (void)endEncoding {
    if (_ended) {
        return;
    }
    _ended = YES;
    // Hand recorded commands back to the command buffer for later translation.
    [self.commandBuffer recordEncoderCommands:_commands];
}

@end
