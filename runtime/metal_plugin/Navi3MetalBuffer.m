#import "Navi3MetalBuffer.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalBuffer {
    MTLResourceOptions _options;
    IOSurfaceRef _iosurface;
    void *_externalBytes;
    NSUInteger _externalLength;
    void (^_deallocator)(void *pointer, NSUInteger length);
    BOOL _ownsHandle;
}
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self = [super init])) {
        _handle = handle;
        _navi3Device = device;
        _options = MTLResourceStorageModeShared;
        _iosurface = NULL;
        _externalBytes = NULL;
        _externalLength = 0;
        _deallocator = nil;
        _ownsHandle = YES;
    }
    return self;
}
- (instancetype)initWithIOSurface:(IOSurfaceRef)iosurface device:(Navi3MetalDevice *)device options:(MTLResourceOptions)options {
    if ((self = [super init])) {
        _handle = NULL;
        _navi3Device = device;
        _options = options;
        _iosurface = iosurface;
        if (_iosurface) CFRetain(_iosurface);
        _externalBytes = NULL;
        _externalLength = 0;
        _deallocator = nil;
        _ownsHandle = NO;
    }
    return self;
}
- (instancetype)initWithBytesNoCopy:(void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options device:(Navi3MetalDevice *)device deallocator:(void (^ _Nullable)(void *pointer, NSUInteger length))deallocator {
    if ((self = [super init])) {
        _handle = NULL;
        _navi3Device = device;
        _options = options;
        _iosurface = NULL;
        _externalBytes = bytes;
        _externalLength = length;
        _deallocator = [deallocator copy];
        _ownsHandle = NO;
    }
    return self;
}
- (void)dealloc {
    if (_handle && _ownsHandle) { navi3_buffer_destroy(_handle); _handle = NULL; }
    if (_iosurface) { CFRelease(_iosurface); _iosurface = NULL; }
    if (_deallocator && _externalBytes) {
        _deallocator(_externalBytes, _externalLength);
        _deallocator = nil;
        _externalBytes = NULL;
    }
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSUInteger)length {
    if (_handle) return (NSUInteger)navi3_buffer_length(_handle);
    if (_iosurface) return (NSUInteger)IOSurfaceGetAllocSize(_iosurface);
    return _externalLength;
}
- (void *)contents {
    if (_handle) return navi3_buffer_contents(_handle);
    if (_iosurface) return IOSurfaceGetBaseAddress(_iosurface);
    return _externalBytes;
}
- (MTLResourceOptions)resourceOptions { return _options; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLStorageMode)storageMode {
    if (_iosurface || _externalBytes) return MTLStorageModeShared;
    return MTLStorageModeShared;
}
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }
- (NSUInteger)allocatedSize { return self.length; }
- (id<MTLHeap>)heap { return nil; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable { }
- (uint64_t)gpuAddress { return (uint64_t)(uintptr_t)self.contents; }
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow { (void)descriptor; (void)offset; (void)bytesPerRow; return nil; }
- (void)didModifyRange:(NSRange)range {
    (void)range;
    // For IOSurface-backed shared buffers this is a no-op (coherent/shared).
}
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range { (void)marker; (void)range; }
- (void)removeAllDebugMarkers { }
- (id<MTLBuffer>)remoteStorageBuffer { return nil; }
- (id<MTLBuffer>)newRemoteBufferViewForDevice:(id<MTLDevice>)device { (void)device; return nil; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (IOSurfaceRef)iosurface { return _iosurface; }
@end
