#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalFence : NSObject <MTLFence>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device;
@end
@interface Navi3MetalEvent : NSObject <MTLEvent>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device;
@end
@interface Navi3MetalSharedEvent : NSObject <MTLSharedEvent>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign) uint64_t signaledValue;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device;
@end
NS_ASSUME_NONNULL_END
