// Navi3MetalBuffer.m
// Host-allocated placeholder buffer. The real path will allocate via the dext
// DMA allocator (system DMA slot) or VRAM once GMC is fully initialized.

#import "Navi3MetalBuffer.h"
#import "Navi3MetalDevice.h"

@implementation Navi3MetalBuffer {
    MTLPurgeableState _purgeableState;
}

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
        _purgeableState = MTLPurgeableStateNonVolatile;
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

- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
    // Metal returns the previous state. The host allocation is never actually
    // discarded: the buffer keeps its contents until dealloc.
    MTLPurgeableState previous = _purgeableState;
    _purgeableState = state;
    return previous;
}

@end
