#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalSampler.h"
#import "Navi3MetalDepthStencil.h"
#import "Navi3MetalLibrary.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalFFI.h"
#import "Navi3MetalHeap.h"
#import "Navi3MetalArgumentEncoder.h"
#import "Navi3MetalIndirectCommandBuffer.h"
#import "Navi3MetalBinaryArchive.h"
#import "Navi3MetalResidencySet.h"
#import "Navi3MetalSync.h"
#import "Navi3MetalRayTracing.h"
#import <mach/mach.h>
#import <IOKit/IOKitLib.h>

static inline uint32_t navi3_swizzle(MTLTextureSwizzle s) { return (uint32_t)s; }

@implementation Navi3MetalDevice {
    NSMutableDictionary *_deviceUserDictionary;
    uint64_t _registryID;
}

- (instancetype)initWithDextHandle:(void *)handle {
    if ((self=[super init])) {
        _dextHandle = handle;
        _vulkanHandle = navi3_vk_device_create(0);
        _acceleratorPort = MACH_PORT_NULL;
        _deviceUserDictionary = [NSMutableDictionary dictionary];
        _registryID = 0;
    }
    return self;
}

// Metal plugin loader entry point (IOGraphics/Metal plugin discovery).
// TODO: verify exact selector/signature on target macOS:
//   - (instancetype)initWithAcceleratorPort:(io_service_t)port          (most common)
//   - (instancetype)initWithAcceleratorPort:(mach_port_t)port
//   - (instancetype)initWithAcceleratorService:(io_service_t)service
// Check with:
//   class-dump -C IOGPUMetalDevice /System/Library/PrivateFrameworks/IOGPU.framework/IOGPU
//   class-dump /System/Library/Extensions/AMDRadeonX6000MTLDriver.bundle/AMDRadeonX6000MTLDriver
//   grep -R "initWithAcceleratorPort" /Library/Developer/KDKs/<KDK>/System/Library/Frameworks
- (instancetype)initWithAcceleratorPort:(io_service_t)port {
#if defined(NAVI3_USE_PRIVATE_MTL_DEVICE) && NAVI3_METAL_BASE_AVAILABLE
    // TODO: verify on target macOS: real private base may require calling super
    // initWithAcceleratorPort: and may return a differently-initialized object.
    // If super implements this selector, prefer:
    //   self = [super initWithAcceleratorPort:port];
    // and then do Navi3-specific setup.
    if ([super respondsToSelector:@selector(initWithAcceleratorPort:)]) {
        self = [(id)super performSelector:@selector(initWithAcceleratorPort:) withObject:(id)(uintptr_t)port];
        // NOTE: passing io_service_t through performSelector is not ABI-correct;
        // kept only as a compile scaffold. Replace with direct call once headers
        // are available: self = [super initWithAcceleratorPort:port];
    } else {
        self = [super init];
    }
    if (self) {
        _dextHandle = NULL;
        _vulkanHandle = navi3_vk_device_create(0);
        _acceleratorPort = port;
        _deviceUserDictionary = [NSMutableDictionary dictionary];
        _registryID = 0;
        if (port != MACH_PORT_NULL) {
            IOObjectRetain(port);
            uint64_t regID = 0;
            if (IORegistryEntryGetRegistryEntryID(port, &regID) == KERN_SUCCESS && regID != 0) {
                _registryID = regID;
            }
        }
    }
    return self;
#else
    // Public-SDK / standalone mode.
    if ((self = [self initWithDextHandle:NULL])) {
        _acceleratorPort = port;
        if (port != MACH_PORT_NULL) {
            // Retain the port; we don't own the service lifetime beyond this retain.
            IOObjectRetain(port);
            uint64_t regID = 0;
            if (IORegistryEntryGetRegistryEntryID(port, &regID) == KERN_SUCCESS && regID != 0) {
                _registryID = regID;
            }
        }
    }
    return self;
#endif
}

- (void)dealloc {
    if (_acceleratorPort != MACH_PORT_NULL) {
        IOObjectRelease(_acceleratorPort);
        _acceleratorPort = MACH_PORT_NULL;
    }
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
- (uint64_t)registryID {
    // Must be a real IORegistry entry ID for the accelerator service when loaded as plugin.
    if (_registryID != 0) return _registryID;
    // Try to resolve from retained accelerator port.
    if (_acceleratorPort != MACH_PORT_NULL) {
        uint64_t regID = 0;
        if (IORegistryEntryGetRegistryEntryID(_acceleratorPort, &regID) == KERN_SUCCESS && regID != 0) {
            _registryID = regID;
            return _registryID;
        }
    }
    // No fake PCI/vendor ID fallback. Returning 0 means "unknown"; callers on real macOS
    // should provide initWithAcceleratorPort: so a real registry ID is available.
    return 0;
}
- (BOOL)isLowPower { return NO; }
- (BOOL)isRemovable { return NO; }
- (BOOL)isHeadless { return NO; /* display-capable RDNA3 card */ }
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
// Capability reporting: be honest but non-zero for families needed by Metal loader.
// TODO: verify exact families/feature sets expected on target macOS for AMD RDNA3.
// Over-reporting can crash; under-reporting makes Metal reject the device.
- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily {
    switch ((NSInteger)gpuFamily) {
        case MTLGPUFamilyApple1: return NO; /* not Apple GPU */
        case MTLGPUFamilyApple2: return NO;
        case MTLGPUFamilyApple3: return NO;
        case MTLGPUFamilyApple4: return NO;
        case MTLGPUFamilyApple5: return NO;
        case MTLGPUFamilyApple6: return NO;
        case MTLGPUFamilyApple7: return NO;
        case MTLGPUFamilyApple8: return NO;
        case MTLGPUFamilyMac1: return YES;
        case MTLGPUFamilyMac2: return YES;
        case MTLGPUFamilyCommon1: return YES;
        case MTLGPUFamilyCommon2: return YES;
        case MTLGPUFamilyCommon3: return YES;
        case MTLGPUFamilyMacCatalyst1: return YES;
        case MTLGPUFamilyMacCatalyst2: return YES;
#ifdef MTLGPUFamilyMetal3
        case MTLGPUFamilyMetal3: return YES; /* RDNA3-class; verify full feature coverage on target macOS */
#endif
#ifdef MTLGPUFamilyMetal4
        case MTLGPUFamilyMetal4: return NO; /* not claimed until validated */
#endif
        default:
            return NO;
    }
}

- (BOOL)supportsFeatureSet:(MTLFeatureSet)featureSet {
    // Legacy feature sets. RDNA3 is modern, but some callers still probe these.
    // TODO: verify against target macOS SDK enum values.
    switch ((NSInteger)featureSet) {
        case MTLFeatureSet_macOS_GPUFamily1_v1:
        case MTLFeatureSet_macOS_GPUFamily1_v2:
        case MTLFeatureSet_macOS_GPUFamily1_v3:
        case MTLFeatureSet_macOS_GPUFamily1_v4:
        case MTLFeatureSet_macOS_GPUFamily2_v1:
            return YES;
        default:
            // Newer macOS GPUFamily2/feature-set enums vary by SDK; accept when name implies macOS.
            @try {
                NSString *name = [NSString stringWithFormat:@"%ld", (long)featureSet];
                (void)name;
            } @catch (__unused id e) {}
            return NO;
    }
}
- (BOOL)supportsTextureSampleCount:(NSUInteger)sampleCount { return sampleCount==1||sampleCount==2||sampleCount==4||sampleCount==8; }
- (MTLReadWriteTextureTier)readWriteTextureSupport { return MTLReadWriteTextureTier1; }
- (MTLArgumentBuffersTier)argumentBuffersSupport { return MTLArgumentBuffersTier2; }
- (BOOL)isDepth24Stencil8PixelFormatSupported { return YES; }
- (BOOL)supports32BitFloatFiltering { return YES; }
- (BOOL)supports32BitMSAA { return YES; }
- (BOOL)supportsQueryTextureLOD { return NO; }
- (BOOL)supportsBCTextureCompression { return YES; }
- (BOOL)supportsPullModelInterpolation { return NO; }

- (NSMutableDictionary *)deviceUserDictionary {
    // WindowServer / Metal internals expect a non-nil mutable dictionary.
    if (!_deviceUserDictionary) _deviceUserDictionary = [NSMutableDictionary dictionary];
    return _deviceUserDictionary;
}

// Legacy/alternate name some stacks probe.
- (NSMutableDictionary *)userDictionary {
    return [self deviceUserDictionary];
}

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

// IOSurface-backed buffer (private SPI on many macOS versions; required by WS).
// TODO: verify exact selector/signature on target macOS (IOGPU/Metal headers).
// Current implementation: copies IOSurface contents into a regular buffer (safe fallback).
- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)iosurface {
    return [self newBufferWithIOSurface:iosurface options:MTLResourceStorageModeShared];
}

- (id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)iosurface options:(MTLResourceOptions)options {
    if (!iosurface) return nil;
    size_t bytes = IOSurfaceGetAllocSize(iosurface);
    if (bytes == 0) {
        size_t h = IOSurfaceGetHeight(iosurface);
        size_t s = IOSurfaceGetBytesPerRow(iosurface);
        bytes = h * s;
    }
    if (bytes == 0) return nil;

    // Zero-copy CPU-visible IOSurface-backed buffer.
    // The IOSurface base address is used directly as buffer contents (shared
    // memory). GPU-side import via Vulkan external memory is not yet wired; when
    // available this should also create/import a VkBuffer/VkDeviceMemory alias.
    IOSurfaceLock(iosurface, 0, NULL);
    void *base = IOSurfaceGetBaseAddress(iosurface);
    IOSurfaceUnlock(iosurface, 0, NULL);
    if (!base) {
        // Fallback: allocate a regular buffer and copy bytes.
        id<MTLBuffer> buf = [self newBufferWithLength:bytes options:options];
        if (!buf) return nil;
        IOSurfaceLock(iosurface, kIOSurfaceLockReadOnly, NULL);
        void *src = IOSurfaceGetBaseAddress(iosurface);
        if (src) memcpy([buf contents], src, bytes);
        IOSurfaceUnlock(iosurface, kIOSurfaceLockReadOnly, NULL);
        return buf;
    }
    return [[Navi3MetalBuffer alloc] initWithIOSurface:iosurface device:self options:options];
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

    // Zero-copy path: import IOSurface as VkImage via VK_EXT_metal_objects.
    // When available, the Vulkan image and IOSurface share memory, so present
    // does not need CPU readback.
    if (iosurface) {
        void *h = navi3_texture_create_from_iosurface(_vulkanHandle, &d, iosurface, (uint32_t)plane);
        if (h) {
            return [[Navi3MetalTexture alloc] initWithHandle:h device:self descriptor:descriptor iosurface:iosurface plane:plane];
        }
    }

    // Fallback: regular GPU texture + CPU readback into IOSurface on present.
    void *h = navi3_texture_create(_vulkanHandle, &d);
    if (!h) return nil;
    return [[Navi3MetalTexture alloc] initWithHandle:h device:self descriptor:descriptor iosurface:iosurface plane:plane];
}

// Private SPI variant with explicit resource options.
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                 iosurface:(IOSurfaceRef)iosurface
                                     plane:(NSUInteger)plane
                                   options:(MTLResourceOptions)options {
    if (descriptor) {
        MTLTextureDescriptor *d = [descriptor copy];
        if (d.storageMode == MTLStorageModeManaged) {
            // IOSurface-backed resources are shared on macOS.
            d.storageMode = MTLStorageModeShared;
        }
        if (options != 0) {
            MTLStorageMode sm = (MTLStorageMode)((options >> MTLResourceStorageModeShift) & 0xFul);
            if (sm != MTLStorageModeManaged) d.storageMode = sm;
        }
        return [self newTextureWithDescriptor:d iosurface:iosurface plane:plane];
    }
    return [self newTextureWithDescriptor:descriptor iosurface:iosurface plane:plane];
}

// Linear/system-memory texture path used by WindowServer / display compositing.
// TODO: verify exact selector/signature on target macOS (IOGPU/Metal headers).
// Fallback: allocate a normal shared/storage-mode-compatible texture. This is not a
// true linear alias but keeps the API surface present for plugin bring-up.
- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                          offset:(NSUInteger)offset
                                     bytesPerRow:(NSUInteger)bytesPerRow
                                   bytesPerImage:(NSUInteger)bytesPerImage {
    (void)offset;
    (void)bytesPerRow;
    (void)bytesPerImage;
    if (!descriptor) return nil;
    MTLTextureDescriptor *d = [descriptor copy];
    if (d.storageMode == MTLStorageModePrivate) {
        d.storageMode = MTLStorageModeShared;
    }
    return [self newTextureWithDescriptor:d];
}

- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                          offset:(NSUInteger)offset
                                     bytesPerRow:(NSUInteger)bytesPerRow {
    NSUInteger bytesPerImage = bytesPerRow * MAX(1, descriptor.height) * MAX(1, descriptor.depth);
    return [self newLinearTextureWithDescriptor:descriptor offset:offset bytesPerRow:bytesPerRow bytesPerImage:bytesPerImage];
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

- (id<MTLLibrary>)newDefaultLibrary {
    NSError *err = nil;
    NSBundle *pluginBundle = [NSBundle bundleForClass:[self class]];
    NSBundle *main = [NSBundle mainBundle];
    for (NSBundle *b in @[pluginBundle ?: [NSNull null], main ?: [NSNull null]]) {
        if (![(id)b isKindOfClass:[NSBundle class]]) continue;
        NSURL *url = [b URLForResource:@"default" withExtension:@"metallib"];
        if (url) {
            id lib = [self newLibraryWithURL:url error:&err];
            if (lib) return lib;
        }
    }
    // Common plugin locations.
    for (NSString *path in @[
        @"/System/Library/Extensions/Navi3MetalPlugin.bundle/Contents/Resources/default.metallib",
        @"/Library/Extensions/Navi3MetalPlugin.bundle/Contents/Resources/default.metallib"
    ]) {
        if ([[NSFileManager defaultManager] fileExistsAtPath:path]) {
            id lib = [self newLibraryWithURL:[NSURL fileURLWithPath:path] error:&err];
            if (lib) return lib;
        }
    }
    return nil;
}
- (id<MTLLibrary>)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError **)error {
    NSBundle *b = bundle ?: [NSBundle bundleForClass:[self class]];
    NSURL *url = [b URLForResource:@"default" withExtension:@"metallib"];
    if (!url) {
        // Fallback to plugin bundle/main bundle for robustness.
        url = [[NSBundle bundleForClass:[self class]] URLForResource:@"default" withExtension:@"metallib"];
    }
    if (!url) url = [[NSBundle mainBundle] URLForResource:@"default" withExtension:@"metallib"];
    if (!url) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"No default.metallib in bundle"}]; return nil; }
    return [self newLibraryWithURL:url error:error];
}
- (id<MTLLibrary>)newLibraryWithFile:(NSString *)filepath error:(NSError **)error {
    if (!filepath) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Nil metallib path"}]; return nil; }
    NSData *data = [NSData dataWithContentsOfFile:filepath options:0 error:error];
    if (!data) return nil;
    return [self newLibraryWithDataInternal:data error:error name:filepath.lastPathComponent];
}
- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError **)error {
    if (!url) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Nil metallib URL"}]; return nil; }
    NSData *data = [NSData dataWithContentsOfURL:url options:0 error:error];
    if (!data) return nil;
    return [self newLibraryWithDataInternal:data error:error name:url.lastPathComponent];
}
- (id<MTLLibrary>)newLibraryWithDataInternal:(NSData *)data error:(NSError **)error name:(NSString *)name {
    (void)name;
    if (!_vulkanHandle || !data || data.length == 0) {
        if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"No Vulkan device or empty metallib data"}];
        return nil;
    }

    // Try Rust binary loader (N3MSL, N3SPV1, UTF-8 MSL, LLVM bitcode/AIR, Apple metallib with embedded AIR bitcode).
    char errbuf[1024] = {0};
    void *h = navi3_library_load_binary((const uint8_t *)data.bytes, data.length, errbuf, sizeof(errbuf));
    if (h) {
        return [[Navi3MetalLibrary alloc] initWithHandle:h device:self];
    }

    NSString *msg = [NSString stringWithUTF8String:errbuf];
    if (msg.length == 0) msg = @"Unsupported metallib/binary shader format";
    if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:msg}];
    return nil;
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
    if (!data) { if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Nil data"}]; return nil; }
    // Copy dispatch_data_t into NSData.
    NSMutableData *m = [NSMutableData data];
    dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *buffer, size_t size) {
        (void)region; (void)offset;
        [m appendBytes:buffer length:size];
        return true;
    });
    return [self newLibraryWithDataInternal:m error:error name:@"data.metallib"];
}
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

// ---- Heaps / residency / argument buffers / indirect commands / archives ----
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)desc {
    // Conservative size estimate: width*height*depth*samples*bpp*mips/layers.
    NSUInteger bpp = 4;
    switch (desc.pixelFormat) {
        case MTLPixelFormatRGBA16Float: case MTLPixelFormatRGBA16Unorm: case MTLPixelFormatRGBA16Snorm: bpp = 8; break;
        case MTLPixelFormatRGBA32Float: case MTLPixelFormatRGBA32Uint: case MTLPixelFormatRGBA32Sint: bpp = 16; break;
        case MTLPixelFormatRG32Float: case MTLPixelFormatRG32Uint: case MTLPixelFormatRG32Sint: bpp = 8; break;
        case MTLPixelFormatR32Float: case MTLPixelFormatR32Uint: case MTLPixelFormatR32Sint: case MTLPixelFormatDepth32Float: bpp = 4; break;
        case MTLPixelFormatDepth32Float_Stencil8: bpp = 5; break;
        default: bpp = 4; break;
    }
    NSUInteger w = MAX(1, desc.width), h = MAX(1, desc.height), d = MAX(1, desc.depth);
    NSUInteger samples = MAX(1, desc.sampleCount);
    NSUInteger layers = MAX(1, desc.arrayLength);
    NSUInteger mips = MAX(1, desc.mipmapLevelCount);
    NSUInteger total = 0;
    for (NSUInteger m = 0; m < mips; m++) {
        NSUInteger mw = MAX(1, w >> m), mh = MAX(1, h >> m), md = MAX(1, d >> m);
        total += mw * mh * md * bpp * samples * layers;
    }
    MTLSizeAndAlign r = {total, 256};
    return r;
}
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    (void)options; MTLSizeAndAlign r = {((length + 255) / 256) * 256, 256}; return r;
}
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)descriptor {
    if (!descriptor) return nil;
    return [[Navi3MetalHeap alloc] initWithDevice:self descriptor:descriptor];
}
- (NSUInteger)minimumLinearTextureAlignmentForPixelFormat:(MTLPixelFormat)format { (void)format; return 256; }
- (NSUInteger)minimumTextureBufferAlignmentForPixelFormat:(MTLPixelFormat)format { (void)format; return 256; }

- (id<MTLFence>)newFence { return [[Navi3MetalFence alloc] initWithDevice:self]; }
- (id<MTLEvent>)newEvent { return [[Navi3MetalEvent alloc] initWithDevice:self]; }
- (id<MTLSharedEvent>)newSharedEvent { return [[Navi3MetalSharedEvent alloc] initWithDevice:self]; }
- (id<MTLSharedEvent>)newSharedEventWithHandle:(MTLSharedEventHandle *)sharedEventHandle { (void)sharedEventHandle; return [[Navi3MetalSharedEvent alloc] initWithDevice:self]; }

- (id<MTLIndirectCommandBuffer>)newIndirectCommandBufferWithDescriptor:(MTLIndirectCommandBufferDescriptor *)descriptor maxCommandCount:(NSUInteger)maxCount options:(MTLResourceOptions)options {
    if (!descriptor) return nil;
    return [[Navi3MetalIndirectCommandBuffer alloc] initWithDevice:self descriptor:descriptor maxCommandCount:maxCount options:options];
}

- (id<MTLArgumentEncoder>)newArgumentEncoderWithArguments:(NSArray<MTLArgumentDescriptor *> *)arguments {
    if (!arguments) return nil;
    return [[Navi3MetalArgumentEncoder alloc] initWithDevice:self arguments:arguments];
}
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferBinding:(id)bufferBinding {
    // Compatibility shim for SDKs exposing MTLBufferBinding. We don't rely on its
    // internals; callers should prefer newArgumentEncoderWithArguments:.
    (void)bufferBinding;
    MTLArgumentDescriptor *d = [MTLArgumentDescriptor argumentDescriptor];
    d.dataType = MTLDataTypePointer;
    d.index = 0;
    d.access = MTLBindingAccessReadWrite;
    d.arrayLength = 1;
    return [self newArgumentEncoderWithArguments:@[d]];
}

- (id<MTLResidencySet>)newResidencySetWithDescriptor:(MTLResidencySetDescriptor *)descriptor error:(NSError **)error {
    if (!descriptor) { if(error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Nil residency set descriptor"}]; return nil; }
    return (id)[[Navi3MetalResidencySet alloc] initWithDevice:self descriptor:descriptor];
}

- (BOOL)supportsCounterSampling:(MTLCounterSamplingPoint)samplingPoint { (void)samplingPoint; return NO; }
- (BOOL)supportsVertexAmplificationCount:(NSUInteger)count { return count==1; }
- (BOOL)supportsDynamicLibraries { return NO; }
- (BOOL)supportsRenderDynamicLibraries { return NO; }
- (id<MTLDynamicLibrary>)newDynamicLibrary:(id<MTLLibrary>)library error:(NSError **)error { (void)library; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Dynamic libraries unsupported"}]; return nil; }
- (id<MTLDynamicLibrary>)newDynamicLibraryWithURL:(NSURL *)url error:(NSError **)error { (void)url; if(error)*error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Dynamic libraries unsupported"}]; return nil; }
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)descriptor error:(NSError **)error {
    (void)descriptor; // descriptor is consulted by callers; archive storage is internal.
    return [[Navi3MetalBinaryArchive alloc] initWithDevice:self];
}

- (BOOL)supportsRaytracing { return navi3_feature_supported(0) != 0; }
- (BOOL)supportsFunctionPointers { return NO; }
- (BOOL)supportsFunctionPointersFromRender { return NO; }
- (BOOL)supportsRaytracingFromRender { return NO; }
- (BOOL)supportsPrimitiveMotionBlur { return NO; }
- (MTLAccelerationStructureSizes)accelerationStructureSizesWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor {
    /* Exact size query requires VK acceleration-structure size query plumbing; return conservative defaults. */
    (void)descriptor;
    MTLAccelerationStructureSizes s = {4096, 4096, 4096};
    return s;
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithSize:(NSUInteger)size {
    if (size == 0) return nil;
    Navi3AccelerationStructureBuildInfo info; memset(&info, 0, sizeof(info));
    info.kind = 0; info.vertex_count = 3; info.vertex_format = 0; info.vertex_stride = 12;
    /* No buffers: create will fail without real geometry; keep a handle-less placeholder when unsupported. */
    char errbuf[1024]={0};
    void* h = NULL;
    if (_vulkanHandle) h = navi3_acceleration_structure_create(_vulkanHandle, &info, errbuf, sizeof(errbuf));
    return [[Navi3MetalAccelerationStructure alloc] initWithDevice:self size:size handle:h];
}
- (id<MTLAccelerationStructure>)newAccelerationStructureWithDescriptor:(MTLAccelerationStructureDescriptor *)descriptor {
    Navi3AccelerationStructureBuildInfo info; memset(&info, 0, sizeof(info));
    /* Best-effort: allocate a BLAS/TLAS backing object; actual geometry is supplied at build time. */
    if ([descriptor isKindOfClass:[MTLInstanceAccelerationStructureDescriptor class]]) {
        MTLInstanceAccelerationStructureDescriptor *d = (MTLInstanceAccelerationStructureDescriptor*)descriptor;
        info.kind = 1;
        info.instance_count = (uint32_t)d.instanceCount;
    } else {
        info.kind = 0;
        info.vertex_count = 3;
        info.vertex_stride = 12;
        info.vertex_format = 0;
    }
    char errbuf[1024]={0};
    void* h = NULL;
    if (_vulkanHandle) h = navi3_acceleration_structure_create(_vulkanHandle, &info, errbuf, sizeof(errbuf));
    return [[Navi3MetalAccelerationStructure alloc] initWithDevice:self size:4096 handle:h];
}

// Mesh shader pipeline creation (VK_EXT_mesh_shader backed; runtime-gated).
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithMeshDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error {
    (void)options; if(reflection)*reflection=nil;
    if (!_vulkanHandle || !descriptor || !descriptor.meshFunction) {
        if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Mesh pipeline requires device and meshFunction"}];
        return nil;
    }
    Navi3MeshPipelineDesc pd = {0};
    if ([descriptor.objectFunction isKindOfClass:[Navi3MetalFunction class]]) pd.object_shader = ((Navi3MetalFunction*)descriptor.objectFunction).handle;
    if ([descriptor.meshFunction isKindOfClass:[Navi3MetalFunction class]]) pd.mesh_shader = ((Navi3MetalFunction*)descriptor.meshFunction).handle;
    if ([descriptor.fragmentFunction isKindOfClass:[Navi3MetalFunction class]]) pd.fragment_shader = ((Navi3MetalFunction*)descriptor.fragmentFunction).handle;
    pd.max_total_threads = (uint32_t)descriptor.maxTotalThreadsPerMeshThreadgroup;
    pd.max_mesh_output_vertices = 0;
    pd.max_mesh_output_primitives = 0;
    char errbuf[1024]={0};
    void* h = navi3_mesh_pipeline_create(_vulkanHandle, &pd, errbuf, sizeof(errbuf));
    if (!h) { if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:[NSString stringWithUTF8String:errbuf]}]; return nil; }
    return [[Navi3MetalMeshPipeline alloc] initWithHandle:h device:self];
}
- (void)newRenderPipelineStateWithMeshDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options completionHandler:(void (^)(id<MTLRenderPipelineState> _Nullable, MTLRenderPipelineReflection * _Nullable, NSError * _Nullable))completionHandler {
    NSError *err=nil; id p=[self newRenderPipelineStateWithMeshDescriptor:descriptor options:options reflection:nil error:&err];
    if (completionHandler) completionHandler(p,nil,err);
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error {
    (void)options; if(reflection)*reflection=nil;
    if (!_vulkanHandle || !descriptor) {
        if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Tile pipeline requires device and descriptor"}];
        return nil;
    }
    /* Tile shaders: compute-emulation only (no native Vulkan tile memory/imageblocks). */
    Navi3TilePipelineDesc pd = {0};
    /* tileFunction is available on MTLTileRenderPipelineDescriptor (SDK-dependent selector). */
    if ([descriptor respondsToSelector:@selector(tileFunction)]) {
        id fn = [(id)descriptor performSelector:@selector(tileFunction)];
        if ([fn isKindOfClass:[Navi3MetalFunction class]]) pd.tile_shader = ((Navi3MetalFunction*)fn).handle;
    }
    pd.tile_width = 0;
    pd.tile_height = 0;
    pd.threadgroup_memory_length = (uint32_t)descriptor.maxTotalThreadsPerThreadgroup;

    char errbuf[1024]={0};
    void* h = navi3_tile_pipeline_create(_vulkanHandle, &pd, errbuf, sizeof(errbuf));
    if (!h) { if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-2 userInfo:@{NSLocalizedDescriptionKey:[NSString stringWithUTF8String:errbuf]}]; return nil; }
    return [[Navi3MetalTilePipeline alloc] initWithHandle:h device:self];
}
- (void)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor options:(MTLPipelineOption)options completionHandler:(void (^)(id<MTLRenderPipelineState> _Nullable, MTLRenderPipelineReflection * _Nullable, NSError * _Nullable))completionHandler {
    NSError *err=nil; id p=[self newRenderPipelineStateWithTileDescriptor:descriptor options:options reflection:nil error:&err];
    if (completionHandler) completionHandler(p,nil,err);
}

- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)textureType pixelFormat:(MTLPixelFormat)pixelFormat sampleCount:(NSUInteger)sampleCount {
    (void)textureType; (void)pixelFormat; (void)sampleCount;
    MTLSize s = {0, 0, 0};
    return s;
}
- (MTLSize)sparseTileSizeWithTextureType:(MTLTextureType)textureType pixelFormat:(MTLPixelFormat)pixelFormat sampleCount:(NSUInteger)sampleCount sparsePageSize:(MTLSparsePageSize)sparsePageSize {
    (void)textureType; (void)pixelFormat; (void)sampleCount; (void)sparsePageSize;
    MTLSize s = {0, 0, 0};
    return s;
}
- (NSUInteger)sparseTileSizeInBytesForSparsePageSize:(MTLSparsePageSize)sparsePageSize {
    (void)sparsePageSize;
    return 0;
}
- (BOOL)supportsSparseTextures { return NO; }

- (void)getDefaultSamplePositions:(MTLSamplePosition *)positions count:(NSUInteger)count { if(positions && count>0){ positions[0].x=0.5; positions[0].y=0.5; } }
@end
