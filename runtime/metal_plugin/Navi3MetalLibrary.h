#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalFunction : NSObject <MTLFunction>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
@end
@interface Navi3MetalLibrary : NSObject <MTLLibrary>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
@end
NS_ASSUME_NONNULL_END
