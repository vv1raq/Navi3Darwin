// Navi3MetalBuffer.m
// Host-allocated placeholder buffer. Real path will allocate via the dext
// DMA allocator (system DMA slot) or VRAM once GMC is fully initialized.

#import "Navi3MetalBuffer.h"
#import "Navi3MetalDevice.h"

@implementation Navi3MetalBuffer

- (instancetype)initWithBytes:(void *)bytes
                       length:(NSUInteger)length
                      options:(MTLResourceOptions)options
                       device:(Navi3MetalDevice *)device {
    self = [super init];
    if (self) {
        _bytes = bytes;
        _length = length;
        _options = options;
        _device = device;
    }
    return self;
}

- (void)dealloc {
    if (_bytes != NULL) {
        free(_bytes);
        _bytes = NULL;
    }
}

- (void *)contents {
    return _bytes;
}

- (NSUInteger)length {
    return _length;
}

- (MTLResourceOptions)options {
    return _options;
}

- (void)setPurgeableState:(MTLPurgeableState)state {
    // TODO: delegate to dext when memory is managed there.
}

- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
    // TODO
    return state;
}

@end
