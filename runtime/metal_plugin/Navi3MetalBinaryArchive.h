#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalBinaryArchive : NSObject <MTLBinaryArchive>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device;
@end
NS_ASSUME_NONNULL_END
