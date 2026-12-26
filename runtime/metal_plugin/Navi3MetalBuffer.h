#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalBuffer : NSObject <MTLBuffer>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, assign, readonly) void *handle;
@property (nonatomic, strong, readonly, nullable) IOSurfaceRef iosurface __attribute__((NSObject));
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device;
- (instancetype)initWithIOSurface:(IOSurfaceRef)iosurface device:(Navi3MetalDevice *)device options:(MTLResourceOptions)options;
- (instancetype)initWithBytesNoCopy:(void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options device:(Navi3MetalDevice *)device deallocator:(void (^ _Nullable)(void *pointer, NSUInteger length))deallocator;
@end
NS_ASSUME_NONNULL_END
