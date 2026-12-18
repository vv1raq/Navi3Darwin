#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalSampler.h"
#import "Navi3MetalDepthStencil.h"
#import "Navi3MetalLibrary.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalFFI.h"

static inline uint32_t navi3_swizzle(MTLTextureSwizzle s) { return (uint32_t)s; }

@implementation Navi3MetalDevice

- (instancetype)initWithDextHandle:(void *)handle {
    if ((self=[super init])) {
        _dextHandle = handle;
        _vulkanHandle = navi3_vk_device_create(0);
    }
    return self;
}
- (void)dealloc {
    if (_vulkanHandle) {
        navi3_device_cleanup(_vulkanHandle);
        navi3_vk_device_destroy(_vulkanHandle);
        _vulkanHandle = NULL;
    }
}
- (NSString *)name {
    if (!_vulkanHandle) return @"Navi3Darwin (RADV unavailable)";
    uint8_t name[256] = {0};
    navi3_vk_device_name(_vulkanHandle, name, sizeof(name));
    return [NSString stringWithUTF8String:(const char *)name] ?: @"AMD Vulkan device";
}
- (uint64_t)registryID { return 0x1002; }
- (BOOL)isLowPower { return NO; }
- (BOOL)isRemovable { return NO; }
- (BOOL)isHeadless { return YES; }
- (BOOL)hasUnifiedMemory { return NO; }
- (uint64_t)recommendedMaxWorkingSetSize { return 512ULL * 1024 * 1024; }
- (MTLDeviceLocation)location { return MTLDeviceLocationExternal; }
- (NSUInteger)locationNumber { return 0; }
- (uint64_t)maxTransferRate { return 0; }
- (NSUInteger)maxThreadgroupMemoryLength { return 65536; }
- (NSUInteger)maxBufferLength { return 0x40000000u; }
- (BOOL)areProgrammableSamplePositionsSupported { return NO; }
- (BOOL)areRasterOrderGroupsSupported { return NO; }
- (BOOL)areBarycentricCoordsSupported { return NO; }
- (BOOL)supportsShaderBarycentricCoordinates { return NO; }
- (NSUInteger)currentAllocatedSize { return 0; }
- (MTLSize)maxThreadsPerThreadgroup { MTLSize s = {1024,1024,1024}; return s; }
- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily { (void)gpuFamily; return NO; }
- (BOOL)supportsFeatureSet:(MTLFeatureSet)featureSet { (void)featureSet; return NO; }
- (BOOL)supportsTextureSampleCount:(NSUInteger)sampleCount { return sampleCount==1||sampleCount==2||sampleCount==4||sampleCount==8; }
- (MTLReadWriteTextureTier)readWriteTextureSupport { return MTLReadWriteTextureTier1; }
- (MTLArgumentBuffersTier)argumentBuffersSupport { return MTLArgumentBuffersTier1; }
- (BOOL)isDepth24Stencil8PixelFormatSupported { return YES; }
- (BOOL)supports32BitFloatFiltering { return YES; }
- (BOOL)supports32BitMSAA { return YES; }
- (BOOL)supportsQueryTextureLOD { return NO; }
- (BOOL)supportsBCTextureCompression { return YES; }
- (BOOL)supportsPullModelInterpolation { return NO; }

- (id<MTLCommandQueue>)newCommandQueue {
    if (!_vulkanHandle) return nil;
    void *q = navi3_queue_create(_vulkanHandle);
    if (!q) return nil;
    return [[Navi3MetalCommandQueue alloc] initWithHandle:q device:self];
}
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)maxCommandBufferCount { (void)maxCommandBufferCount; return [self newCommandQueue]; }

- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    if (!_vulkanHandle || length == 0) return nil;
    void *h = navi3_buffer_create(_vulkanHandle, (uint64_t)length, (uint32_t)options);
    if (!h) return nil;
    return [[Navi3MetalBuffer alloc] initWithHandle:h device:self];
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options {
    id<MTLBuffer> b = [self newBufferWithLength:length options:options];
    if (b && pointer) memcpy([b contents], pointer, length);
    return b;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *pointer, NSUInteger length))deallocator {
    (void)deallocator; // copy for now; zero-copy requires external-memory import
    id<MTLBuffer> b = [self newBufferWithBytes:pointer length:length options:options];
    if (deallocator) deallocator(pointer, length);
    return b;
}

- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    if (!_vulkanHandle || !descriptor) return nil;
    Navi3TextureDesc d = {0};
    d.texture_type = (uint32_t)descriptor.textureType;
    d.pixel_format = (uint32_t)descriptor.pixelFormat;
    d.width = (uint32_t)descriptor.width;
    d.height = (uint32_t)descriptor.height;
    d.depth = (uint32_t)MAX(1, descriptor.depth);
    d.mipmap_level_count = (uint32_t)MAX(1, descriptor.mipmapLevelCount);
    d.sample_count = (uint32_t)MAX(1, descriptor.sampleCount);
    d.array_length = (uint32_t)MAX(1, descriptor.arrayLength);
    d.usage = (uint32_t)descriptor.usage;
    d.storage_mode = (uint32_t)descriptor.storageMode;
    d.swizzle_r = navi3_swizzle(descriptor.swizzle.red);
    d.swizzle_g = navi3_swizzle(descriptor.swizzle.green);
    d.swizzle_b = navi3_swizzle(descriptor.swizzle.blue);
    d.swizzle_a = navi3_swizzle(descriptor.swizzle.alpha);
    void *h = navi3_texture_create(_vulkanHandle, &d);
    if (!h) return nil;
    return [[Navi3MetalTexture alloc] initWithHandle:h device:self descriptor:descriptor];
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor iosurface:(IOSurfaceRef)iosurface plane:(NSUInteger)plane {
    (void)iosurface; (void)plane; return [self newTextureWithDescriptor:descriptor];
}
- (id<MTLTexture>)newTextureViewFrom:(Navi3MetalTexture *)parent descriptor:(MTLTextureDescriptor *)descriptor {
    if (!_vulkanHandle || !parent) return nil;
    void *h = navi3_texture_create_view(parent.handle, (uint32_t)descriptor.pixelFormat, (uint32_t)descriptor.textureType,
        0, (uint32_t)MAX(1,descriptor.mipmapLevelCount), 0, (uint32_t)MAX(1,descriptor.arrayLength),
        0,0,0,0);
    if (!h) return nil;
    return [[Navi3MetalTexture alloc] initWithHandle:h device:self parent:parent descriptor:descriptor];
}

- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)descriptor {
    if (!_vulkanHandle || !descriptor) return nil;
    Navi3SamplerDesc d = {0};
    d.min_filter = (uint32_t)descriptor.minFilter;
    d.mag_filter = (uint32_t)descriptor.magFilter;
    d.mip_filter = (uint32_t)descriptor.mipFilter;
    d.s_address = (uint32_t)descriptor.sAddressMode;
    d.t_address = (uint32_t)descriptor.tAddressMode;
    d.r_address = (uint32_t)descriptor.rAddressMode;
    d.border_color = (uint32_t)descriptor.borderColor;
    d.normalized_coordinates = descriptor.normalizedCoordinates ? 1 : 0;
    d.lod_min_clamp = descriptor.lodMinClamp;
    d.lod_max_clamp = descriptor.lodMaxClamp;
    d.max_anisotropy = (uint32_t)descriptor.maxAnisotropy;
    d.compare_function = (uint32_t)descriptor.compareFunction;
    d.compare_enabled = (descriptor.compareFunction != MTLCompareFunctionNever) ? 1 : 0;
    d.support_argument_buffers = descriptor.supportArgumentBuffers ? 1 : 0;
    void *h = navi3_sampler_create(_vulkanHandle, &d);
    if (!h) return nil;
    return [[Navi3MetalSampler alloc] initWithHandle:h device:self descriptor:descriptor];
}

- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)descriptor {
    if (!_vulkanHandle || !descriptor) return nil;
    Navi3DepthStencilDesc d = {0};
    d.depth_compare_function = (uint32_t)descriptor.depthCompareFunction;
    d.depth_write_enabled = descriptor.isDepthWriteEnabled ? 1 : 0;
    d.front.compare_function = (uint32_t)descriptor.frontFaceStencil.stencilCompareFunction;
    d.front.stencil_failure_operation = (uint32_t)descriptor.frontFaceStencil.stencilFailureOperation;
    d.front.depth_failure_operation = (uint32_t)descriptor.frontFaceStencil.depthFailureOperation;
    d.front.depth_stencil_pass_operation = (uint32_t)descriptor.frontFaceStencil.depthStencilPassOperation;
    d.front.read_mask = descriptor.frontFaceStencil.readMask;
    d.front.write_mask = descriptor.frontFaceStencil.writeMask;
    d.back.compare_function = (uint32_t)descriptor.backFaceStencil.stencilCompareFunction;
    d.back.stencil_failure_operation = (uint32_t)descriptor.backFaceStencil.stencilFailureOperation;
    d.back.depth_failure_operation = (uint32_t)descriptor.backFaceStencil.depthFailureOperation;
    d.back.depth_stencil_pass_operation = (uint32_t)descriptor.backFaceStencil.depthStencilPassOperation;
    d.back.read_mask = descriptor.backFaceStencil.readMask;
    d.back.write_mask = descriptor.backFaceStencil.writeMask;
    // Enable stencil when descriptor differs from default-keep/always.
    d.stencil_enabled = (d.front.compare_function != MTLCompareFunctionAlways || d.back.compare_function != MTLCompareFunctionAlways ||
        d.front.stencil_failure_operation || d.front.depth_failure_operation || d.front.depth_stencil_pass_operation ||
        d.back.stencil_failure_operation || d.back.depth_failure_operation || d.back.depth_stencil_pass_operation) ? 1 : 0;
    void *h = navi3_depth_stencil_create(_vulkanHandle, &d);
    if (!h) return nil;
    return [[Navi3MetalDepthStencil alloc] initWithHandle:h device:self];
}

- (id<MTLLibrary>)newDefaultLibrary { return nil; }
- (id<MTLLibrary>)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError **)error { (void)bundle; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"No default metallib bundled"}]; return nil; }
- (id<MTLLibrary>)newLibraryWithFile:(NSString *)filepath error:(NSError **)error { (void)filepath; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Metallib file loading not implemented"}]; return nil; }
- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError **)error { (void)url; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Metallib URL loading not implemented"}]; return nil; }
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error { (void)data; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Precompiled metallib not implemented"}]; return nil; }
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error {
    (void)options;
    if (!_vulkanHandle || !source) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"No Vulkan device or source"}]; return nil; }
    NSData *data = [source dataUsingEncoding:NSUTF8StringEncoding];
    char errbuf[1024] = {0};
    void *h = navi3_library_compile((const char *)data.bytes, data.length, errbuf, sizeof(errbuf));
    if (!h) {
        NSString *msg = [NSString stringWithUTF8String:errbuf];
        if (msg.length==0) msg = @"MSL compilation failed";
        if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:msg}];
        return nil;
    }
    return [[Navi3MetalLibrary alloc] initWithHandle:h device:self];
}
- (void)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options completionHandler:(MTLNewLibraryCompletionHandler)completionHandler {
    NSError *err=nil; id<MTLLibrary> lib=[self newLibraryWithSource:source options:options error:&err]; if(completionHandler) completionHandler(lib,err);
}

- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor error:(NSError **)error {
    if (!_vulkanHandle || !descriptor) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"No device/descriptor"}]; return nil; }
    Navi3MetalFunction *vf = (Navi3MetalFunction *)descriptor.vertexFunction;
    Navi3MetalFunction *ff = (Navi3MetalFunction *)descriptor.fragmentFunction;
    if (![vf isKindOfClass:[Navi3MetalFunction class]] || ![ff isKindOfClass:[Navi3MetalFunction class]]) {
        if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Pipeline requires Navi3MetalFunction vertex/fragment functions"}];
        return nil;
    }
    NSUInteger count = descriptor.colorAttachments ? 8 : 0;
    // count active attachments
    NSUInteger active = 0;
    for (NSUInteger i=0;i<8;i++) { if (descriptor.colorAttachments[i].pixelFormat != MTLPixelFormatInvalid) active = i+1; }
    Navi3ColorAttachmentDesc colors[8]; memset(colors,0,sizeof(colors));
    for (NSUInteger i=0;i<active;i++) {
        MTLRenderPipelineColorAttachmentDescriptor *a = descriptor.colorAttachments[i];
        colors[i].pixel_format = (uint32_t)a.pixelFormat;
        colors[i].write_mask = (uint32_t)a.writeMask;
        colors[i].blending_enabled = a.isBlendingEnabled ? 1 : 0;
        colors[i].source_rgb = (uint32_t)a.sourceRGBBlendFactor;
        colors[i].destination_rgb = (uint32_t)a.destinationRGBBlendFactor;
        colors[i].rgb_operation = (uint32_t)a.rgbBlendOperation;
        colors[i].source_alpha = (uint32_t)a.sourceAlphaBlendFactor;
        colors[i].destination_alpha = (uint32_t)a.destinationAlphaBlendFactor;
        colors[i].alpha_operation = (uint32_t)a.alphaBlendOperation;
    }
    // vertex attributes/layouts
    Navi3VertexBindingDesc bindings[31]; uint32_t bindCount=0; memset(bindings,0,sizeof(bindings));
    Navi3VertexAttributeDesc attrs[31]; uint32_t attrCount=0; memset(attrs,0,sizeof(attrs));
    if (descriptor.vertexDescriptor) {
        for (uint32_t i=0;i<31;i++) {
            MTLVertexBufferLayoutDescriptor *l = descriptor.vertexDescriptor.layouts[i];
            if (l && l.stride > 0) { bindings[bindCount].index=i; bindings[bindCount].stride=(uint32_t)l.stride; bindings[bindCount].step_function=(uint32_t)l.stepFunction; bindCount++; }
        }
        for (uint32_t i=0;i<31;i++) {
            MTLVertexAttributeDescriptor *a = descriptor.vertexDescriptor.attributes[i];
            if (a && a.format != MTLVertexFormatInvalid) { attrs[attrCount].location=i; attrs[attrCount].binding=(uint32_t)a.bufferIndex; attrs[attrCount].offset=(uint32_t)a.offset; attrs[attrCount].format=(uint32_t)a.format; attrCount++; }
        }
    }
    Navi3RenderPipelineDesc pd = {0};
    pd.vertex_function = vf.handle;
    pd.fragment_function = ff.handle;
    pd.color_count = (uint32_t)active;
    pd.colors = active?colors:NULL;
    pd.depth_format = (uint32_t)descriptor.depthAttachmentPixelFormat;
    pd.stencil_format = (uint32_t)descriptor.stencilAttachmentPixelFormat;
    pd.sample_count = (uint32_t)MAX(1, descriptor.rasterSampleCount ?: descriptor.sampleCount);
    pd.raster_sample_count = (uint32_t)MAX(1, descriptor.rasterSampleCount ?: descriptor.sampleCount);
    pd.alpha_to_coverage = descriptor.isAlphaToCoverageEnabled ? 1 : 0;
    pd.alpha_to_one = descriptor.isAlphaToOneEnabled ? 1 : 0;
    pd.rasterization_enabled = descriptor.isRasterizationEnabled ? 1 : 0;
    pd.vertex_bindings = bindCount?bindings:NULL;
    pd.vertex_binding_count = bindCount;
    pd.vertex_attributes = attrCount?attrs:NULL;
    pd.vertex_attribute_count = attrCount;
    char errbuf[1024]={0};
    void *h = navi3_render_pipeline_create(_vulkanHandle, &pd, errbuf, sizeof(errbuf));
    if (!h) {
        if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:[NSString stringWithUTF8String:errbuf]}];
        return nil;
    }
    return [[Navi3MetalRenderPipeline alloc] initWithHandle:h device:self descriptor:descriptor];
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor completionHandler:(MTLNewRenderPipelineStateCompletionHandler)completionHandler {
    NSError *err=nil; id<MTLRenderPipelineState> p=[self newRenderPipelineStateWithDescriptor:descriptor error:&err]; if(completionHandler) completionHandler(p,err);
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error {
    (void)options; if(reflection)*reflection=nil; return [self newRenderPipelineStateWithDescriptor:descriptor error:error];
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)completionHandler {
    NSError *err=nil; id<MTLRenderPipelineState> p=[self newRenderPipelineStateWithDescriptor:descriptor options:options reflection:nil error:&err]; if(completionHandler) completionHandler(p,nil,err);
}

- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)computeFunction error:(NSError **)error {
    if (!_vulkanHandle || ![computeFunction isKindOfClass:[Navi3MetalFunction class]]) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Invalid compute function"}]; return nil; }
    Navi3MetalFunction *f = (Navi3MetalFunction *)computeFunction;
    char errbuf[1024]={0};
    void *h = navi3_compute_pipeline_create(_vulkanHandle, f.handle, errbuf, sizeof(errbuf));
    if (!h) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:[NSString stringWithUTF8String:errbuf]}]; return nil; }
    return [[Navi3MetalComputePipeline alloc] initWithHandle:h device:self];
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)computeFunction completionHandler:(MTLNewComputePipelineStateCompletionHandler)completionHandler {
    NSError *err=nil; id<MTLComputePipelineState> p=[self newComputePipelineStateWithFunction:computeFunction error:&err]; if(completionHandler) completionHandler(p,err);
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)computeFunction options:(MTLPipelineOption)options reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
    (void)options; if(reflection)*reflection=nil; return [self newComputePipelineStateWithFunction:computeFunction error:error];
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)computeFunction options:(MTLPipelineOption)options completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)completionHandler {
    NSError *err=nil; id<MTLComputePipelineState> p=[self newComputePipelineStateWithFunction:computeFunction options:options reflection:nil error:&err]; if(completionHandler) completionHandler(p,nil,err);
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor options:(MTLPipelineOption)options reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
    (void)options; if(reflection)*reflection=nil; return [self newComputePipelineStateWithFunction:descriptor.computeFunction error:error];
}
- (void)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor options:(MTLPipelineOption)options completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)completionHandler {
    NSError *err=nil; id<MTLComputePipelineState> p=[self newComputePipelineStateWithDescriptor:descriptor options:options reflection:nil error:&err]; if(completionHandler) completionHandler(p,nil,err);
}

// Many protocol selectors exist; provide minimal stubs for common ones.
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)desc { (void)desc; MTLSizeAndAlign r={0,1}; return r; }
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options { (void)options; MTLSizeAndAlign r={length,256}; return r; }
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor { (void)descriptor; return nil; }
- (NSUInteger)minimumLinearTextureAlignmentForPixelFormat:(MTLPixelFormat)format { (void)format; return 256; }
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)format { (void)format; return 256; }
- (id<MTLFence>)newFence { return nil; }
- (id<MTLEvent>)newEvent { return nil; }
- (id<MTLSharedEvent>)newSharedEvent { return nil; }
- (id<MTLSharedEvent>)newSharedEventWithHandle:(MTLSharedEventHandle *)sharedEventHandle { (void)sharedEventHandle; return nil; }
- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor maxCommandCount:(NSUInteger)maxCount options:(MTLResourceOptions)options { (void)descriptor; (void)maxCount; (void)options; return nil; }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithArguments:(NSArray<MTLArgumentDescriptor *> *)arguments { (void)arguments; return nil; }
- (BOOL)supportsCounterSampling:(MTLCounterSamplingPoint)samplingPoint { (void)samplingPoint; return NO; }
- (BOOL)supportsVertexAmplificationCount:(NSUInteger)count { return count==1; }
- (BOOL)supportsDynamicLibraries { return NO; }
- (BOOL)supportsRenderDynamicLibraries { return NO; }
- (id<MTLDynamicLibrary>)newDynamicLibrary:(id<MTLLibrary>)library error:(NSError **)error { (void)library; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Dynamic libraries unsupported"}]; return nil; }
- (id<MTLDynamicLibrary>)newDynamicLibraryWithURL:(NSURL *)url error:(NSError **)error { (void)url; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Dynamic libraries unsupported"}]; return nil; }
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)descriptor error:(NSError **)error { (void)descriptor; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Binary archives unsupported"}]; return nil; }
- (BOOL)supportsRaytracing { return NO; }
- (BOOL)supportsFunctionPointers { return NO; }
- (BOOL)supportsFunctionPointersFromRender { return NO; }
- (BOOL)supportsRaytracingFromRender { return NO; }
- (BOOL)supportsPrimitiveMotionBlur { return NO; }
- (void)getDefaultSamplePositions:(MTLSamplePosition *)positions count:(NSUInteger)count { if(positions && count>0){ positions[0].x=0.5; positions[0].y=0.5; } }
@end
