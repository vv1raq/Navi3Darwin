// Navi3MetalBuffer.h

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalDevice;

@interface Navi3MetalBuffer : NSObject <MTLBuffer>

@property (nonatomic, assign, readonly) void *bytes;
@property (nonatomic, assign, readonly) NSUInteger length;
@property (nonatomic, assign, readonly) MTLResourceOptions options;
@property (nonatomic, weak, readonly) Navi3MetalDevice *device;

- (instancetype)initWithBytes:(void *)bytes
                       length:(NSUInteger)length
                      options:(MTLResourceOptions)options
                       device:(Navi3MetalDevice *)device;

@end

NS_ASSUME_NONNULL_END
