#import "Navi3MetalBuffer.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalBuffer {
    MTLResourceOptions _options;
}
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self = [super init])) {
        _handle = handle;
        _navi3Device = device;
        _options = MTLResourceStorageModeShared;
    }
    return self;
}
- (void)dealloc {
    if (_handle) { navi3_buffer_destroy(_handle); _handle = NULL; }
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSUInteger)length { return _handle ? (NSUInteger)navi3_buffer_length(_handle) : 0; }
- (void *)contents { return _handle ? navi3_buffer_contents(_handle) : NULL; }
- (MTLResourceOptions)resourceOptions { return _options; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
- (MTLHazardTrackingMode)hazardTrackingMode { return MTLHazardTrackingModeDefault; }
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state { (void)state; return MTLPurgeableStateNonVolatile; }
- (NSUInteger)allocatedSize { return self.length; }
- (id<MTLHeap>)heap { return nil; }
- (BOOL)isAliasable { return NO; }
- (void)makeAliasable { }
- (uint64_t)gpuAddress { return (uint64_t)(uintptr_t)self.contents; }
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset bytesPerRow:(NSUInteger)bytesPerRow { (void)descriptor; (void)offset; (void)bytesPerRow; return nil; }
- (void)didModifyRange:(NSRange)range { (void)range; }
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range { (void)marker; (void)range; }
- (void)removeAllDebugMarkers { }
- (id<MTLBuffer>)remoteStorageBuffer { return nil; }
- (id<MTLBuffer>)newRemoteBufferViewForDevice:(id<MTLDevice>)device { (void)device; return nil; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
@end
