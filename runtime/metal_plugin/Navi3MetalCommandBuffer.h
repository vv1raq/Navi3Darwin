// Navi3MetalCommandBuffer.h

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalCommandQueue;

@interface Navi3MetalCommandBuffer : NSObject <MTLCommandBuffer>

@property (nonatomic, weak, readonly) Navi3MetalCommandQueue *queue;
@property (nonatomic, assign) BOOL committed;
@property (nonatomic, assign) BOOL completed;

- (instancetype)initWithQueue:(Navi3MetalCommandQueue *)queue;

@end

NS_ASSUME_NONNULL_END
