// Navi3MetalDevice.h
// Minimal MTLDevice implementation backed by the Rust runtime.
// Loaded by macOS when the dext advertises MetalPluginName/ClassName.

#import <Metal/Metal.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

@interface Navi3MetalDevice : NSObject <MTLDevice>

/// Opaque dext IOUserClient handle passed from the kernel driver.
@property (nonatomic, assign, readonly) void *dextHandle;
/// Opaque Rust-owned Vulkan instance/device context. NULL when RADV is unavailable.
@property (nonatomic, assign, readonly) void *vulkanHandle;

/// Creates a device bound to a dext handle and attempts RADV Vulkan bring-up.
- (instancetype)initWithDextHandle:(void *)handle;

@end

NS_ASSUME_NONNULL_END
