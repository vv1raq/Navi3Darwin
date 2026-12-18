#import "Navi3MetalSampler.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"
@implementation Navi3MetalSampler { MTLSamplerDescriptor *_desc; }
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device descriptor:(MTLSamplerDescriptor *)descriptor {
    if ((self=[super init])) { _handle = handle; _navi3Device = device; _desc = [descriptor copy]; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_sampler_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return _desc.label; }
- (MTLResourceID)gpuResourceID { MTLResourceID rid={0}; return rid; }
@end
