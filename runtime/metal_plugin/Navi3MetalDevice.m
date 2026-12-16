// Navi3MetalDevice.m
// Core MTLDevice implementation. Most methods are stubs until RADV provides a
// real Vulkan device on top of the dext handle. Buffers are host memory, not
// dext DMA or VRAM allocations; see runtime/metal_plugin/README.md.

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
    // Placeholder: the dext does not expose its IORegistry entry ID to the
    // plugin yet. Report the AMD vendor ID rather than inventing an entry ID.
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
    // Placeholder: the plugin does not query VRAM size from the dext yet. This
    // is a host-memory budget for the CPU-visible placeholder buffers, not VRAM.
    return 512ULL * 1024 * 1024;
}

- (nullable id<MTLCommandQueue>)newCommandQueue {
    // No Vulkan queue exists yet, so the queue handle carries only the dext
    // handle (vk_device/vk_queue stay NULL).
    void *handle = navi3_create_queue(self.dextHandle, NULL);
    if (handle == NULL) {
        return nil;
    }
    return [[Navi3MetalCommandQueue alloc] initWithHandle:handle
                                                   device:self];
}

- (nullable id<MTLBuffer>)newBufferWithLength:(NSUInteger)length
                                      options:(MTLResourceOptions)options {
    if (length == 0) {
        return nil;
    }
    // Host-memory placeholder: the dext DMA allocator is not wired into the
    // Metal plugin yet. The buffer is CPU-visible only and must not be treated
    // as a GPU-visible dext allocation.
    void *ptr = malloc(length);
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
    if (pointer == NULL || length == 0) {
        return nil;
    }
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
