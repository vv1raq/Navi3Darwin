// Navi3MetalDevice.h
// Minimal MTLDevice implementation backed by the Rust runtime.
// Loaded by macOS when the dext advertises MetalPluginName/ClassName.

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface Navi3MetalDevice : NSObject <MTLDevice>

/// Opaque dext IOUserClient handle passed from the kernel driver.
@property (nonatomic, assign, readonly) void *dextHandle;

/// Creates a device bound to a dext handle.
- (instancetype)initWithDextHandle:(void *)handle;

@end

NS_ASSUME_NONNULL_END
