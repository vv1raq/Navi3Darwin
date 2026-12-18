#import "Navi3MetalSync.h"
#import "Navi3MetalDevice.h"

@implementation Navi3MetalFence
- (instancetype)initWithDevice:(Navi3MetalDevice *)device { if((self=[super init])) _navi3Device=device; return self; }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
@end

@implementation Navi3MetalEvent
- (instancetype)initWithDevice:(Navi3MetalDevice *)device { if((self=[super init])) _navi3Device=device; return self; }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
@end

@implementation Navi3MetalSharedEvent
- (instancetype)initWithDevice:(Navi3MetalDevice *)device { if((self=[super init])) { _navi3Device=device; _signaledValue=0; } return self; }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (MTLSharedEventHandle *)newSharedEventHandle { return nil; }
- (void)notifyListener:(id)listener atValue:(uint64_t)value block:(MTLSharedEventNotificationBlock)block {
    (void)listener;
    if (value <= _signaledValue) { if (block) block(self, value); }
    /* No async signaling in this backend; listener would be notified on signal. */
}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds {
    (void)milliseconds;
    return value <= _signaledValue;
}
@end
