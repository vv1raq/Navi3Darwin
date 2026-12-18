#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalCommandBuffer;
@interface Navi3MetalComputeEncoder : NSObject <MTLComputeCommandEncoder>
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb;
@end
NS_ASSUME_NONNULL_END
