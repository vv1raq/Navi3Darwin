#import "Navi3MetalRenderEncoder.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalSampler.h"
#import "Navi3MetalDepthStencil.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalFFI.h"
#import "Navi3MetalIndirectCommandBuffer.h"

static inline void *bufHandle(id<MTLBuffer> b) { return [b isKindOfClass:[Navi3MetalBuffer class]] ? ((Navi3MetalBuffer *)b).handle : NULL; }
static inline void *texHandle(id<MTLTexture> t) { return [t isKindOfClass:[Navi3MetalTexture class]] ? ((Navi3MetalTexture *)t).handle : NULL; }
static inline void *samplerHandle(id<MTLSamplerState> s) { return [s isKindOfClass:[Navi3MetalSampler class]] ? ((Navi3MetalSampler *)s).handle : NULL; }
static inline void *dsHandle(id<MTLDepthStencilState> s) { return [s isKindOfClass:[Navi3MetalDepthStencil class]] ? ((Navi3MetalDepthStencil *)s).handle : NULL; }

@implementation Navi3MetalRenderEncoder {
    Navi3MetalCommandBuffer *_cb;
    BOOL _ended;
    BOOL _meshMode;
    Navi3MetalMeshPipeline *_meshPipeline;
    NSMutableArray<Navi3MetalBuffer *> *_transientBuffers;
}
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb descriptor:(MTLRenderPassDescriptor *)desc {
    if ((self=[super init])) {
        _cb = cb;
        _transientBuffers = [NSMutableArray array];
        Navi3RenderPassDesc d; memset(&d,0,sizeof(d));
        d.layers = 1;
        for (NSUInteger i=0;i<8;i++) {
            MTLRenderPassColorAttachmentDescriptor *a = desc.colorAttachments[i];
            if (!a || !a.texture) continue;
            d.colors[d.color_count].texture = texHandle(a.texture);
            d.colors[d.color_count].load_action = (uint32_t)a.loadAction;
            d.colors[d.color_count].store_action = (uint32_t)a.storeAction;
            d.colors[d.color_count].clear_r = a.clearColor.red;
            d.colors[d.color_count].clear_g = a.clearColor.green;
            d.colors[d.color_count].clear_b = a.clearColor.blue;
            d.colors[d.color_count].clear_a = a.clearColor.alpha;
            d.width = (uint32_t)a.texture.width;
            d.height = (uint32_t)a.texture.height;
            d.layers = (uint32_t)MAX(1, a.texture.arrayLength);
            d.color_count++;
        }
        if (desc.depthAttachment && desc.depthAttachment.texture) {
            d.has_depth = 1;
            d.depth_texture = texHandle(desc.depthAttachment.texture);
            d.depth_load_action = (uint32_t)desc.depthAttachment.loadAction;
            d.depth_store_action = (uint32_t)desc.depthAttachment.storeAction;
            d.clear_depth = (float)desc.depthAttachment.clearDepth;
            d.width = d.width ?: (uint32_t)desc.depthAttachment.texture.width;
            d.height = d.height ?: (uint32_t)desc.depthAttachment.texture.height;
        }
        if (desc.stencilAttachment && desc.stencilAttachment.texture) {
            d.has_stencil = 1;
            d.stencil_texture = texHandle(desc.stencilAttachment.texture);
            d.stencil_load_action = (uint32_t)desc.stencilAttachment.loadAction;
            d.stencil_store_action = (uint32_t)desc.stencilAttachment.storeAction;
            d.clear_stencil = desc.stencilAttachment.clearStencil;
        }
        navi3_cmd_begin_render_pass(cb.handle, &d);
    }
    return self;
}
- (id<MTLDevice>)device { return (id)_cb.device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (void)endEncoding { if(!_ended){ _ended=YES; navi3_cmd_end_encoding(_cb.handle);} }
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup { }
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipelineState {
    if ([pipelineState isKindOfClass:[Navi3MetalRenderPipeline class]]) {
        navi3_cmd_set_render_pipeline(_cb.handle, ((Navi3MetalRenderPipeline*)pipelineState).handle);
        return;
    }
    if ([pipelineState isKindOfClass:[Navi3MetalMeshPipeline class]]) {
        _meshPipeline = (Navi3MetalMeshPipeline*)pipelineState;
        if (!_meshMode) {
            /* Mesh draws use a separate mesh encoder in the backend; switch modes. */
            navi3_cmd_end_encoding(_cb.handle); /* end render pass */
            navi3_cmd_begin_mesh(_cb.handle);
            _meshMode = YES;
        }
        navi3_cmd_set_mesh_pipeline(_cb.handle, _meshPipeline.handle);
        return;
    }
}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)depthStencilState {
    navi3_cmd_set_depth_stencil(_cb.handle, depthStencilState && [depthStencilState isKindOfClass:[Navi3MetalDepthStencil class]] ? ((Navi3MetalDepthStencil*)depthStencilState).handle : NULL);
}
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (!bytes || length == 0) { navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_VERTEX, (uint32_t)index, NULL, 0); return; }
    Navi3MetalDevice *dev = (Navi3MetalDevice *)_cb.device;
    if (!dev || !dev.vulkanHandle) return;
    void *handle = navi3_buffer_create(dev.vulkanHandle, (uint64_t)length, 0);
    if (!handle) return;
    void *contents = navi3_buffer_contents(handle);
    if (contents) memcpy(contents, bytes, length);
    Navi3MetalBuffer *b = [[Navi3MetalBuffer alloc] initWithHandle:handle device:dev];
    if (!b) { navi3_buffer_destroy(handle); return; }
    [_transientBuffers addObject:b];
    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_VERTEX, (uint32_t)index, b.handle, 0);
}
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_VERTEX, (uint32_t)index, bufHandle(buffer), (uint64_t)offset);
}
- (void)setVertexBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)offset;(void)index; }
- (void)setVertexBuffers:(const id<MTLBuffer> __nullable *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range {
    for (NSUInteger i=0;i<range.length;i++) [self setVertexBuffer:buffers?buffers[i]:nil offset:offsets?offsets[i]:0 atIndex:range.location+i];
}
- (void)setVertexTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index { navi3_cmd_bind_texture(_cb.handle, NAVI3_STAGE_VERTEX, (uint32_t)index, texHandle(texture)); }
- (void)setVertexTextures:(const id<MTLTexture> __nullable *)textures withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setVertexTexture:textures?textures[i]:nil atIndex:range.location+i]; }
- (void)setVertexSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index { navi3_cmd_bind_sampler(_cb.handle, NAVI3_STAGE_VERTEX, (uint32_t)index, samplerHandle(sampler)); }
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __nullable *)samplers withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setVertexSamplerState:samplers?samplers[i]:nil atIndex:range.location+i]; }
- (void)setVertexSamplerState:(id<MTLSamplerState>)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index { (void)lodMinClamp;(void)lodMaxClamp; [self setVertexSamplerState:sampler atIndex:index]; }
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __nullable *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range { (void)lodMinClamps;(void)lodMaxClamps; [self setVertexSamplerStates:samplers withRange:range]; }
- (void)setViewport:(MTLViewport)viewport { navi3_cmd_set_viewport(_cb.handle, viewport.originX, viewport.originY, viewport.width, viewport.height, viewport.znear, viewport.zfar); }
- (void)setViewports:(const MTLViewport *)viewports count:(NSUInteger)count { if(count>0) [self setViewport:viewports[0]]; }
- (void)setFrontFacingWinding:(MTLWinding)frontFacingWinding { navi3_cmd_set_winding(_cb.handle, (uint32_t)frontFacingWinding); }
- (void)setCullMode:(MTLCullMode)cullMode { navi3_cmd_set_cull_mode(_cb.handle, (uint32_t)cullMode); }
- (void)setDepthClipMode:(MTLDepthClipMode)depthClipMode { navi3_cmd_set_depth_clip_mode(_cb.handle, (uint32_t)depthClipMode); }
- (void)setDepthBias:(float)depthBias slopeScale:(float)slopeScale clamp:(float)clamp { navi3_cmd_set_depth_bias(_cb.handle, depthBias, slopeScale, clamp); }
- (void)setScissorRect:(MTLScissorRect)rect { navi3_cmd_set_scissor(_cb.handle, (int32_t)rect.x, (int32_t)rect.y, (uint32_t)rect.width, (uint32_t)rect.height); }
- (void)setScissorRects:(const MTLScissorRect *)scissorRects count:(NSUInteger)count { if(count>0) [self setScissorRect:scissorRects[0]]; }
- (void)setTriangleFillMode:(MTLTriangleFillMode)fillMode { navi3_cmd_set_triangle_fill_mode(_cb.handle, (uint32_t)fillMode); }
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index {
    if (!bytes || length == 0) { navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_FRAGMENT, (uint32_t)index, NULL, 0); return; }
    Navi3MetalDevice *dev = (Navi3MetalDevice *)_cb.device;
    if (!dev || !dev.vulkanHandle) return;
    void *handle = navi3_buffer_create(dev.vulkanHandle, (uint64_t)length, 0);
    if (!handle) return;
    void *contents = navi3_buffer_contents(handle);
    if (contents) memcpy(contents, bytes, length);
    Navi3MetalBuffer *b = [[Navi3MetalBuffer alloc] initWithHandle:handle device:dev];
    if (!b) { navi3_buffer_destroy(handle); return; }
    [_transientBuffers addObject:b];
    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_FRAGMENT, (uint32_t)index, b.handle, 0);
}
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index { navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_FRAGMENT, (uint32_t)index, bufHandle(buffer), (uint64_t)offset); }
- (void)setFragmentBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)offset;(void)index; }
- (void)setFragmentBuffers:(const id<MTLBuffer> __nullable *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setFragmentBuffer:buffers?buffers[i]:nil offset:offsets?offsets[i]:0 atIndex:range.location+i]; }
- (void)setFragmentTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index { navi3_cmd_bind_texture(_cb.handle, NAVI3_STAGE_FRAGMENT, (uint32_t)index, texHandle(texture)); }
- (void)setFragmentTextures:(const id<MTLTexture> __nullable *)textures withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setFragmentTexture:textures?textures[i]:nil atIndex:range.location+i]; }
- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index { navi3_cmd_bind_sampler(_cb.handle, NAVI3_STAGE_FRAGMENT, (uint32_t)index, samplerHandle(sampler)); }
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __nullable *)samplers withRange:(NSRange)range { for(NSUInteger i=0;i<range.length;i++) [self setFragmentSamplerState:samplers?samplers[i]:nil atIndex:range.location+i]; }
- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler lodMinClamp:(float)lodMinClamp lodMaxClamp:(float)lodMaxClamp atIndex:(NSUInteger)index { (void)lodMinClamp;(void)lodMaxClamp; [self setFragmentSamplerState:sampler atIndex:index]; }
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __nullable *)samplers lodMinClamps:(const float *)lodMinClamps lodMaxClamps:(const float *)lodMaxClamps withRange:(NSRange)range { (void)lodMinClamps;(void)lodMaxClamps; [self setFragmentSamplerStates:samplers withRange:range]; }
- (void)setBlendColorRed:(float)red green:(float)green blue:(float)blue alpha:(float)alpha { navi3_cmd_set_blend_color(_cb.handle, red, green, blue, alpha); }
- (void)setStencilReferenceValue:(uint32_t)referenceValue { navi3_cmd_set_stencil_reference(_cb.handle, referenceValue); }
- (void)setStencilFrontReferenceValue:(uint32_t)frontReferenceValue backReferenceValue:(uint32_t)backReferenceValue { (void)backReferenceValue; navi3_cmd_set_stencil_reference(_cb.handle, frontReferenceValue); }
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset { (void)mode; (void)offset; }
- (void)setColorStoreAction:(MTLStoreAction)storeAction atIndex:(NSUInteger)colorAttachmentIndex { (void)storeAction; (void)colorAttachmentIndex; }
- (void)setDepthStoreAction:(MTLStoreAction)storeAction { (void)storeAction; }
- (void)setStencilStoreAction:(MTLStoreAction)storeAction { (void)storeAction; }
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType vertexStart:(NSUInteger)vertexStart vertexCount:(NSUInteger)vertexCount instanceCount:(NSUInteger)instanceCount {
    navi3_cmd_draw(_cb.handle, (uint32_t)primitiveType, (uint32_t)vertexStart, (uint32_t)vertexCount, (uint32_t)instanceCount, 0);
}
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType vertexStart:(NSUInteger)vertexStart vertexCount:(NSUInteger)vertexCount {
    [self drawPrimitives:primitiveType vertexStart:vertexStart vertexCount:vertexCount instanceCount:1];
}
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType indirectBuffer:(id<MTLBuffer>)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset { (void)primitiveType;(void)indirectBuffer;(void)indirectBufferOffset; }
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType indexBuffer:(id<MTLBuffer>)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset instanceCount:(NSUInteger)instanceCount {
    navi3_cmd_draw_indexed(_cb.handle, (uint32_t)primitiveType, (uint32_t)indexCount, (uint32_t)indexType, bufHandle(indexBuffer), (uint64_t)indexBufferOffset, 0, (uint32_t)instanceCount, 0);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType indexBuffer:(id<MTLBuffer>)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset {
    [self drawIndexedPrimitives:primitiveType indexCount:indexCount indexType:indexType indexBuffer:indexBuffer indexBufferOffset:indexBufferOffset instanceCount:1];
}
- (void)drawPrimitives:(MTLPrimitiveType)primitiveType vertexStart:(NSUInteger)vertexStart vertexCount:(NSUInteger)vertexCount instanceCount:(NSUInteger)instanceCount baseInstance:(NSUInteger)baseInstance {
    navi3_cmd_draw(_cb.handle, (uint32_t)primitiveType, (uint32_t)vertexStart, (uint32_t)vertexCount, (uint32_t)instanceCount, (uint32_t)baseInstance);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType indexCount:(NSUInteger)indexCount indexType:(MTLIndexType)indexType indexBuffer:(id<MTLBuffer>)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset instanceCount:(NSUInteger)instanceCount baseVertex:(NSInteger)baseVertex baseInstance:(NSUInteger)baseInstance {
    navi3_cmd_draw_indexed(_cb.handle, (uint32_t)primitiveType, (uint32_t)indexCount, (uint32_t)indexType, bufHandle(indexBuffer), (uint64_t)indexBufferOffset, (int32_t)baseVertex, (uint32_t)instanceCount, (uint32_t)baseInstance);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)primitiveType indexType:(MTLIndexType)indexType indexBuffer:(id<MTLBuffer>)indexBuffer indexBufferOffset:(NSUInteger)indexBufferOffset indirectBuffer:(id<MTLBuffer>)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset { (void)primitiveType;(void)indexType;(void)indexBuffer;(void)indexBufferOffset;(void)indirectBuffer;(void)indirectBufferOffset; }

- (void)drawMeshThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerObjectThreadgroup:(MTLSize)threadsPerObjectThreadgroup threadsPerMeshThreadgroup:(MTLSize)threadsPerMeshThreadgroup {
    (void)threadsPerObjectThreadgroup; (void)threadsPerMeshThreadgroup;
    if (!_cb || !_cb.handle) return;
    if (!_meshMode) {
        navi3_cmd_end_encoding(_cb.handle);
        navi3_cmd_begin_mesh(_cb.handle);
        _meshMode = YES;
        if (_meshPipeline) navi3_cmd_set_mesh_pipeline(_cb.handle, _meshPipeline.handle);
    }
    navi3_cmd_draw_mesh_threadgroups(_cb.handle, (uint32_t)threadgroupsPerGrid.width, (uint32_t)threadgroupsPerGrid.height, (uint32_t)threadgroupsPerGrid.depth);
}

- (void)drawMeshThreads:(MTLSize)threadsPerGrid threadsPerObjectThreadgroup:(MTLSize)threadsPerObjectThreadgroup threadsPerMeshThreadgroup:(MTLSize)threadsPerMeshThreadgroup {
    MTLSize tg = threadsPerMeshThreadgroup;
    if (tg.width == 0) tg.width = 1;
    if (tg.height == 0) tg.height = 1;
    if (tg.depth == 0) tg.depth = 1;
    MTLSize groups = MTLSizeMake((threadsPerGrid.width + tg.width - 1) / tg.width,
                                 (threadsPerGrid.height + tg.height - 1) / tg.height,
                                 (threadsPerGrid.depth + tg.depth - 1) / tg.depth);
    [self drawMeshThreadgroups:groups threadsPerObjectThreadgroup:threadsPerObjectThreadgroup threadsPerMeshThreadgroup:threadsPerMeshThreadgroup];
}

- (void)drawMeshThreadgroups:(MTLSize)threadgroupsPerGrid threadsPerObjectThreadgroup:(MTLSize)threadsPerObjectThreadgroup threadsPerMeshThreadgroup:(MTLSize)threadsPerMeshThreadgroup withIndirectBuffer:(id<MTLBuffer>)indirectBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset {
    (void)threadgroupsPerGrid; (void)threadsPerObjectThreadgroup; (void)threadsPerMeshThreadgroup;
    if (!_cb || !_cb.handle) return;
    if (!_meshMode) {
        navi3_cmd_end_encoding(_cb.handle);
        navi3_cmd_begin_mesh(_cb.handle);
        _meshMode = YES;
        if (_meshPipeline) navi3_cmd_set_mesh_pipeline(_cb.handle, _meshPipeline.handle);
    }
    void *buf = ([indirectBuffer isKindOfClass:[Navi3MetalBuffer class]]) ? ((Navi3MetalBuffer*)indirectBuffer).handle : NULL;
    navi3_cmd_draw_mesh_threadgroups_indirect(_cb.handle, buf, (uint64_t)indirectBufferOffset, 1, 12);
}
- (void)textureBarrier { }
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages { (void)fence; (void)stages; }
- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages { (void)fence; (void)stages; }
- (void)setThreadgroupMemoryLength:(NSUInteger)length offset:(NSUInteger)offset atIndex:(NSUInteger)index { (void)length; (void)offset; (void)index; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage { (void)resource; (void)usage; }
- (void)useResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage { (void)resources; (void)count; (void)usage; }
- (void)useResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages { (void)resource; (void)usage; (void)stages; }
- (void)useResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages { (void)resources; (void)count; (void)usage; (void)stages; }
- (void)useHeap:(id<MTLHeap>)heap { (void)heap; }
- (void)useHeaps:(const id<MTLHeap> __nonnull *)heaps count:(NSUInteger)count { (void)heaps; (void)count; }
- (void)useHeap:(id<MTLHeap>)heap stages:(MTLRenderStages)stages { (void)heap; (void)stages; }
- (void)useHeaps:(const id<MTLHeap> __nonnull *)heaps count:(NSUInteger)count stages:(MTLRenderStages)stages { (void)heaps; (void)count; (void)stages; }
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandBuffer withRange:(NSRange)executionRange {
    if (![indirectCommandBuffer isKindOfClass:[Navi3MetalIndirectCommandBuffer class]]) return;
    Navi3MetalIndirectCommandBuffer *icb = (Navi3MetalIndirectCommandBuffer *)indirectCommandBuffer;
    NSUInteger end = MIN(executionRange.location + executionRange.length, [icb maxCommandCount]);
    Navi3MetalDevice *dev = _cb.navi3Queue.navi3Device;
    void *vk = dev ? dev.vulkanHandle : NULL;
    for (NSUInteger i = executionRange.location; i < end; i++) {
        const Navi3ICBCommand *c = [icb commandAtIndex:i];
        if (!c) continue;
        if (c->type == Navi3ICBCommandDraw) {
            for (uint32_t b = 0; b < c->vertexBufferCount && b < 31; b++) {
                if (c->vertexBufferHandle[b])
                    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_VERTEX, b, (void *)(uintptr_t)c->vertexBufferHandle[b], c->vertexBufferOffset[b]);
            }
            // Real GPU-indirect path: upload draw args to Vulkan buffer and issue vkCmdDrawIndirect.
            typedef struct { uint32_t vertexCount, instanceCount, firstVertex, firstInstance; } VkDrawIndirectCommandLike;
            VkDrawIndirectCommandLike args = { c->indexCount /*vertexCount*/, c->instanceCount, c->vertexStart, c->baseInstance };
            void *ind = navi3_buffer_create(vk, sizeof(args), 0);
            if (ind) {
                void *p = navi3_buffer_contents(ind);
                if (p) memcpy(p, &args, sizeof(args));
                navi3_cmd_draw_indirect(_cb.handle, ind, 0, 1, sizeof(args));
                // keep buffer alive until command buffer completes; stash handle in cb-retained list via device cleanup not available here.
                // Leak-safe compromise: destroy after commit is impossible here, so encode direct draw as fallback only if buffer creation fails.
                // To keep correctness, also issue no-op destroy deferred by attaching to _transientBuffers.
                Navi3MetalBuffer *wrap = [[Navi3MetalBuffer alloc] initWithHandle:ind device:dev];
                if (wrap) [_transientBuffers addObject:wrap]; else navi3_buffer_destroy(ind);
            } else {
                navi3_cmd_draw(_cb.handle, c->primitive, c->vertexStart, c->indexCount, c->instanceCount, c->baseInstance);
            }
        } else if (c->type == Navi3ICBCommandDrawIndexed) {
            for (uint32_t b = 0; b < c->vertexBufferCount && b < 31; b++) {
                if (c->vertexBufferHandle[b])
                    navi3_cmd_bind_buffer(_cb.handle, NAVI3_STAGE_VERTEX, b, (void *)(uintptr_t)c->vertexBufferHandle[b], c->vertexBufferOffset[b]);
            }
            typedef struct { uint32_t indexCount, instanceCount, firstIndex, vertexOffset, firstInstance; } VkDrawIndexedIndirectCommandLike;
            VkDrawIndexedIndirectCommandLike args = { c->indexCount, c->instanceCount, 0, (uint32_t)c->baseVertex, c->baseInstance };
            void *ind = navi3_buffer_create(vk, sizeof(args), 0);
            if (ind) {
                void *p = navi3_buffer_contents(ind);
                if (p) memcpy(p, &args, sizeof(args));
                navi3_cmd_draw_indexed_indirect(_cb.handle, ind, 0, 1, sizeof(args), (void *)(uintptr_t)c->indexBufferHandle, c->indexType);
                Navi3MetalBuffer *wrap = [[Navi3MetalBuffer alloc] initWithHandle:ind device:dev];
                if (wrap) [_transientBuffers addObject:wrap]; else navi3_buffer_destroy(ind);
            } else {
                navi3_cmd_draw_indexed(_cb.handle, c->primitive, c->indexCount, c->indexType,
                    (void *)(uintptr_t)c->indexBufferHandle, c->indexBufferOffset,
                    c->baseVertex, c->instanceCount, c->baseInstance);
            }
        }
        /* DrawPatches: not supported (no tessellation pipeline path). */
    }
}
- (void)executeCommandsInBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandbuffer indirectBuffer:(id<MTLBuffer>)indirectRangeBuffer indirectBufferOffset:(NSUInteger)indirectBufferOffset {
    if (![indirectCommandbuffer isKindOfClass:[Navi3MetalIndirectCommandBuffer class]]) return;
    Navi3MetalIndirectCommandBuffer *icb = (Navi3MetalIndirectCommandBuffer *)indirectCommandbuffer;
    // GPU-indirect range buffer path: read execution ranges from the provided buffer and execute.
    if ([indirectRangeBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
        Navi3MetalBuffer *rangeBuf = (Navi3MetalBuffer *)indirectRangeBuffer;
        const uint8_t *base = (const uint8_t *)rangeBuf.contents;
        if (base) {
            // MTLIndirectCommandBufferExecutionRange: { uint32_t location; uint32_t length; }
            typedef struct { uint32_t location; uint32_t length; } Range;
            const Range *r = (const Range *)(base + indirectBufferOffset);
            // Execute the range specified by GPU-provided/indirect buffer contents.
            NSRange rr = NSMakeRange(r->location, r->length);
            [self executeCommandsInBuffer:indirectCommandbuffer withRange:rr];
            return;
        }
    }
    (void)indirectRangeBuffer; (void)indirectBufferOffset;
    [self executeCommandsInBuffer:indirectCommandbuffer withRange:NSMakeRange(0, [icb maxCommandCount])];
}
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)afterStages beforeStages:(MTLRenderStages)beforeStages { (void)scope; (void)afterStages; (void)beforeStages; }
- (void)memoryBarrierWithResources:(const id<MTLResource> __nonnull *)resources count:(NSUInteger)count afterStages:(MTLRenderStages)afterStages beforeStages:(MTLRenderStages)beforeStages { (void)resources; (void)count; (void)afterStages; (void)beforeStages; }
- (void)sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)sampleBuffer atSampleIndex:(NSUInteger)sampleIndex withBarrier:(BOOL)barrier { (void)sampleBuffer; (void)sampleIndex; (void)barrier; }
@end
