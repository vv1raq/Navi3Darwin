#import "Navi3MetalTexture.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalTexture {
    MTLTextureDescriptor *_desc;
    __weak Navi3MetalTexture *_parent;
    BOOL _owns;
    IOSurfaceRef _iosurface;
    NSUInteger _iosurfacePlane;
}
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLTextureDescriptor *)descriptor {
    return [self initWithHandle:handle device:device parent:nil descriptor:descriptor];
}
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device parent:(Navi3MetalTexture *)parent descriptor:(MTLTextureDescriptor *)descriptor {
    if ((self = [super init])) {
        _handle = handle;
        _navi3Device = device;
        _desc = [descriptor copy];
        _parent = parent;
        _owns = YES;
        _iosurface = NULL;
        _iosurfacePlane = 0;
    }
    return self;
}
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLTextureDescriptor *)descriptor iosurface:(nullable IOSurfaceRef)iosurface plane:(NSUInteger)plane {
    if ((self = [self initWithHandle:handle device:device parent:nil descriptor:descriptor])) {
        if (iosurface) {
            _iosurface = (IOSurfaceRef)CFRetain(iosurface);
            _iosurfacePlane = plane;
        }
    }
    return self;
}
- (void)_setIOSurface:(nullable IOSurfaceRef)iosurface {
    if (_iosurface == iosurface) return;
    if (_iosurface) CFRelease(_iosurface);
    _iosurface = iosurface;
    if (_iosurface) CFRetain(_iosurface);
}
- (void)dealloc {
    if (_iosurface) { CFRelease(_iosurface); _iosurface = NULL; }
    if (_handle && _owns) { navi3_texture_destroy(_handle); _handle = NULL; }
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (MTLTextureType)textureType { return _desc.textureType; }
- (MTLPixelFormat)pixelFormat { return _desc.pixelFormat; }
- (NSUInteger)width { return _desc.width; }
- (NSUInteger)height { return _desc.height; }
- (NSUInteger)depth { return _desc.depth; }
- (NSUInteger)mipmapLevelCount { return _desc.mipmapLevelCount; }
- (NSUInteger)sampleCount { return _desc.sampleCount; }
- (NSUInteger)arrayLength { return _desc.arrayLength; }
- (MTLTextureUsage)usage { return _desc.usage; }
- (BOOL)isFramebufferOnly { return NO; }
- (BOOL)isShareable { return NO; }
- (BOOL)allowGPUOptimizedContents { return YES; }
- (MTLResourceOptions)resourceOptions { return _desc.resourceOptions; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLStorageMode)storageMode { return _desc.storageMode; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }
- (NSUInteger)allocatedSize { return 0; }
- (id<MTLHeap>)heap { return nil; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable { }
- (id<MTLTexture>)parentTexture { return (id)_parent; }
- (NSUInteger)parentRelativeLevel { return 0; }
- (NSUInteger)parentRelativeSlice { return 0; }
- (id<MTLBuffer>)buffer { return nil; }
- (NSUInteger)bufferOffset { return 0; }
- (NSUInteger)bufferBytesPerRow { return 0; }
- (IOSurfaceRef)iosurface { return _iosurface; }
- (NSUInteger)iosurfacePlane { return _iosurfacePlane; }
- (MTLTextureSwizzleChannels)swizzle { MTLTextureSwizzleChannels c = {MTLTextureSwizzleRed, MTLTextureSwizzleGreen, MTLTextureSwizzleBlue, MTLTextureSwizzleAlpha}; return c; }
- (NSUInteger)firstMipmapInTail { return 0; }
- (NSUInteger)tailSizeInBytes { return 0; }
- (BOOL)isSparse { return NO; }
- (MTLTextureCompressionType)compressionType { return MTLTextureCompressionTypeLossless; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid = {0}; return rid; }
- (id<MTLTexture>)remoteStorageTexture { return nil; }
- (id<MTLTexture>)newRemoteTextureViewForDevice:(id<MTLDevice>)device { (void)device; return nil; }
- (void)getBytes:(void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level {
    [self getBytes:pixelBytes bytesPerRow:bytesPerRow bytesPerImage:0 fromRegion:region mipmapLevel:level slice:0];
}
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level withBytes:(const void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow {
    [self replaceRegion:region mipmapLevel:level slice:0 withBytes:pixelBytes bytesPerRow:bytesPerRow bytesPerImage:0];
}
- (void)getBytes:(void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow bytesPerImage:(NSUInteger)bytesPerImage fromRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice {
    if (!_handle || !pixelBytes) return;
    navi3_texture_get_bytes(_navi3Device.vulkanHandle, _handle,
        (uint32_t)region.origin.x,(uint32_t)region.origin.y,(uint32_t)region.origin.z,
        (uint32_t)region.size.width,(uint32_t)region.size.height,(uint32_t)region.size.depth,
        (uint32_t)level,(uint32_t)slice, pixelBytes, (uint64_t)bytesPerRow, (uint64_t)bytesPerImage);
}
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice withBytes:(const void *)pixelBytes bytesPerRow:(NSUInteger)bytesPerRow bytesPerImage:(NSUInteger)bytesPerImage {
    if (!_handle || !pixelBytes) return;
    navi3_texture_replace_region(_navi3Device.vulkanHandle, _handle,
        (uint32_t)region.origin.x,(uint32_t)region.origin.y,(uint32_t)region.origin.z,
        (uint32_t)region.size.width,(uint32_t)region.size.height,(uint32_t)region.size.depth,
        (uint32_t)level,(uint32_t)slice, pixelBytes, (uint64_t)bytesPerRow, (uint64_t)bytesPerImage);
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat {
    MTLTextureDescriptor *d = [_desc copy];
    d.pixelFormat = pixelFormat;
    return [_navi3Device newTextureViewFrom:self descriptor:d];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat textureType:(MTLTextureType)textureType levels:(NSRange)levelRange slices:(NSRange)sliceRange {
    MTLTextureDescriptor *d = [_desc copy];
    d.pixelFormat = pixelFormat;
    d.textureType = textureType;
    d.mipmapLevelCount = levelRange.length;
    d.arrayLength = sliceRange.length;
    void *h = navi3_texture_create_view(_handle, (uint32_t)pixelFormat, (uint32_t)textureType,
        (uint32_t)levelRange.location, (uint32_t)levelRange.length,
        (uint32_t)sliceRange.location, (uint32_t)sliceRange.length,
        0,0,0,0);
    if (!h) return nil;
    return [[Navi3MetalTexture alloc] initWithHandle:h device:_navi3Device parent:self descriptor:d];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)pixelFormat textureType:(MTLTextureType)textureType levels:(NSRange)levelRange slices:(NSRange)sliceRange swizzle:(MTLTextureSwizzleChannels)swizzle {
    MTLTextureDescriptor *d = [_desc copy];
    d.pixelFormat = pixelFormat;
    d.textureType = textureType;
    void *h = navi3_texture_create_view(_handle, (uint32_t)pixelFormat, (uint32_t)textureType,
        (uint32_t)levelRange.location, (uint32_t)levelRange.length,
        (uint32_t)sliceRange.location, (uint32_t)sliceRange.length,
        (uint32_t)swizzle.red, (uint32_t)swizzle.green, (uint32_t)swizzle.blue, (uint32_t)swizzle.alpha);
    if (!h) return nil;
    return [[Navi3MetalTexture alloc] initWithHandle:h device:_navi3Device parent:self descriptor:d];
}
- (MTLSharedTextureHandle *)newSharedTextureHandle { return nil; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
@end
