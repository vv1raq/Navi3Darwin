#import "Navi3MetalDepthStencil.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"
@implementation Navi3MetalDepthStencil
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle=handle; _navi3Device=device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_depth_stencil_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
@end
