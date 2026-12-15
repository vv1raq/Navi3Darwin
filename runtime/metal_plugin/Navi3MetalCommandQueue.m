// Navi3MetalCommandQueue.m

#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandBuffer.h"

extern void navi3_destroy_queue(void *queue_handle);

@implementation Navi3MetalCommandQueue

- (instancetype)initWithHandle:(void *)handle
                        device:(Navi3MetalDevice *)device {
    self = [super init];
    if (self) {
        _handle = handle;
        _device = device;
    }
    return self;
}

- (void)dealloc {
    if (_handle != NULL) {
        navi3_destroy_queue(_handle);
        _handle = NULL;
    }
}

- (nullable id<MTLCommandBuffer>)commandBuffer {
    return [[Navi3MetalCommandBuffer alloc] initWithQueue:self];
}

- (void)insertDebugCaptureBoundary {
    // No-op: no Metal capture support yet.
}

@end
