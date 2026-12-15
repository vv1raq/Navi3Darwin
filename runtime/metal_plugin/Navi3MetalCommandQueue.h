// Navi3MetalCommandQueue.h

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalDevice;

@interface Navi3MetalCommandQueue : NSObject <MTLCommandQueue>

@property (nonatomic, assign, readonly) void *handle;
@property (nonatomic, weak, readonly) Navi3MetalDevice *device;

- (instancetype)initWithHandle:(void *)handle
                        device:(Navi3MetalDevice *)device;

@end

NS_ASSUME_NONNULL_END
