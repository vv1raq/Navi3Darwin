#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
NS_ASSUME_NONNULL_BEGIN
@class Navi3MetalDevice;
@interface Navi3MetalArgumentEncoder : NSObject <MTLArgumentEncoder>
@property (nonatomic, weak, readonly) Navi3MetalDevice *navi3Device;
@property (nonatomic, strong, readonly) NSArray<MTLArgumentDescriptor *> *arguments;
@property (nonatomic, assign, readonly) NSUInteger encodedLength;
@property (nonatomic, assign, readonly) NSUInteger alignment;
- (instancetype)initWithDevice:(Navi3MetalDevice *)device arguments:(NSArray<MTLArgumentDescriptor *> *)arguments;
@end
NS_ASSUME_NONNULL_END
