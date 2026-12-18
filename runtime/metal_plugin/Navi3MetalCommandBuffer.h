#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalCommandQueue;
@interface Navi3MetalCommandBuffer : NSObject <MTLCommandBuffer>
@property (nonatomic, weak, readonly) Navi3MetalCommandQueue *navi3Queue;
@property (nonatomic, assign, readonly) void *handle;
- (instancetype)initWithHandle:(void *)handle queue:(Navi3MetalCommandQueue *)queue;
@end
NS_ASSUME_NONNULL_END
