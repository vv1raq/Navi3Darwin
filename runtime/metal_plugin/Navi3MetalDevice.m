// Navi3MetalDevice.m
// Core MTLDevice implementation. Most methods are stubs until RADV
// provides a real Vulkan device on top of the dext handle.

#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalBuffer.h"

// Rust FFI: defined in runtime/src/metal/mod.rs
extern void *navi3_create_queue(void *dext_handle, void *vk_queue);
extern int   navi3_submit(void *queue_handle, void **cmds, uint32_t count);
extern void  navi3_destroy_queue(void *queue_handle);

@implementation Navi3MetalDevice

- (instancetype)initWithDextHandle:(void *)handle {
    self = [super init];
    if (self) {
        _dextHandle = handle;
    }
    return self;
}

- (NSString *)name {
    return @"Navi3Darwin Metal (bring-up)";
}

- (uint64_t)registryID {
    // Placeholder: real ID would come from the dext's IORegistry entry.
    return 0x1002;
}

- (BOOL)isLowPower {
    return NO;
}

- (BOOL)isRemovable {
    return NO;
}

- (BOOL)isHeadless {
    // No display output yet: keep headless until DCN 3.2 boot display works.
    return YES;
}

- (BOOL)hasUnifiedMemory {
    return NO;
}

- (uint64_t)recommendedMaxWorkingSetSize {
    // Conservative default until GMC reports real VRAM size.
    return 512ULL * 1024 * 1024;
}

- (nullable id<MTLCommandQueue>)newCommandQueue {
    void *handle = navi3_create_queue(self.dextHandle, NULL);
    if (handle == NULL) {
        return nil;
    }
    return [[Navi3MetalCommandQueue alloc] initWithHandle:handle
                                                   device:self];
}

- (nullable id<MTLBuffer>)newBufferWithLength:(NSUInteger)length
                                      options:(MTLResourceOptions)options {
    // Allocate through the dext DMA allocator (system DMA slot for now).
    // Real impl: VkBuffer + VkDeviceMemory via RADV on top of the dext.
    void *ptr = NULL;
    if (length == 0) {
        return nil;
    }
    // Placeholder allocation: real path calls into the dext via IOUserClient.
    ptr = malloc(length);
    if (ptr == NULL) {
        return nil;
    }
    return [[Navi3MetalBuffer alloc] initWithBytes:ptr
                                            length:length
                                           options:options
                                            device:self];
}

- (nullable id<MTLBuffer>)newBufferWithBytes:(const void *)pointer
                                      length:(NSUInteger)length
                                     options:(MTLResourceOptions)options {
    id<MTLBuffer> buf = [self newBufferWithLength:length options:options];
    if (buf != nil) {
        memcpy(buf.contents, pointer, length);
    }
    return buf;
}

// --- Unsupported Metal features (return nil / no-op until later) ---

- (nullable id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
    return nil;
}

- (nullable id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
    return nil;
}

- (nullable id<MTLLibrary>)newDefaultLibrary {
    return nil;
}

- (nullable id<MTLLibrary>)newLibraryWithSource:(NSString *)source
                                       options:(nullable MTLCompileOptions *)options
                                         error:(NSError **)error {
    if (error) {
        *error = [NSError errorWithDomain:@"Navi3Metal"
                                     code:-1
                                 userInfo:@{NSLocalizedDescriptionKey: @"Metal library compilation not implemented"}];
    }
    return nil;
}

@end
