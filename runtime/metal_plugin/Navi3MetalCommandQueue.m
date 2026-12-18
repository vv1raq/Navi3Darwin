#import "Navi3MetalCommandQueue.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalFFI.h"
@implementation Navi3MetalCommandQueue
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle = handle; _navi3Device = device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_queue_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (id<MTLCommandBuffer>)commandBuffer {
    if (!_handle) return nil;
    void *cb = navi3_cmdbuf_create(_handle);
    if (!cb) return nil;
    return [[Navi3MetalCommandBuffer alloc] initWithHandle:cb queue:self];
}
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)descriptor { (void)descriptor; return [self commandBuffer]; }
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return [self commandBuffer]; }
- (void)insertDebugCaptureBoundary { }
@end
