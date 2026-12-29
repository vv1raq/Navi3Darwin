#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <mach/mach.h>

NS_ASSUME_NONNULL_BEGIN

@class Navi3MetalTexture;

/*
 * Navi3MetalDevice — Metal plugin principal class for AMD RDNA3 (Navi3Darwin).
 *
 * === Why this matters ===
 * Metal discovers GPU plugins by:
 *   1) matching IOService("IOAccelerator"/"IOAcceleratorES") in IORegistry
 *   2) reading MetalPluginName / MetalPluginClassName properties
 *   3) loading <MetalPluginName>.bundle from an IOGraphics plugin search path
 *   4) instantiating NSPrincipalClass and expecting it to be a Metal device class
 *      compatible with the private IOGPU/Metal plugin contract
 *   5) calling initWithAcceleratorPort: (or equivalent) with the IOService port
 *
 * A plain NSObject<MTLDevice> may compile against public SDK but is commonly
 * rejected by the real Metal/WindowServer loader because it is not an IOGPU
 * device subclass. Therefore this file supports two modes:
 *
 *   - PUBLIC_SDK (default): NSObject<MTLDevice>
 *       Compiles with public Metal.framework headers. Useful for standalone tests
 *       and API-coverage builds. NOT expected to be accepted by WindowServer.
 *
 *   - PRIVATE_IOGPU (define NAVI3_USE_PRIVATE_MTL_DEVICE=1):
 *       Inherits from a private IOGPU/Metal base class. Required for real plugin
 *       loading on target macOS. The exact base class/signature MUST be verified
 *       against the target macOS KDK/class-dump.
 *
 * === Realistic choice for RDNA3 ===
 * Prefer IOGPUMetalDevice (or the target-macOS equivalent IOGPU device shim)
 * when available in headers, because AMD/IOGPU-style external GPU plugins on
 * Intel macOS are observed in the IOGPU family. If the target headers expose
 * only _MTLDevice as the concrete base, use _MTLDevice.
 *
 * Verify on target macOS:
 *   class-dump /System/Library/PrivateFrameworks/IOGPU.framework/IOGPU | grep -E "IOGPUMetalDevice|_MTLDevice|initWithAcceleratorPort"
 *   class-dump /System/Library/Extensions/AMDRadeonX6000MTLDriver.bundle/AMDRadeonX6000MTLDriver | grep initWithAcceleratorPort
 *   nm -gU /System/Library/PrivateFrameworks/IOGPU.framework/IOGPU | c++filt | grep initWithAcceleratorPort
 *   grep -R "initWithAcceleratorPort" /Library/Developer/KDKs/<KDK>/System/Library/Frameworks
 *
 * KDK headers (install matching KDK for target macOS):
 *   /Library/Developer/KDKs/<version>/System/Library/Frameworks/Metal.framework/Headers/MTLDevice_Private.h
 *   /Library/Developer/KDKs/<version>/System/Library/PrivateFrameworks/IOGPU.framework/Headers/IOGPUMetalDevice.h
 */

/*
 * Default to private-base mode so the plugin is shaped for real Metal/IOGPU
 * loading on target macOS. When private headers are unavailable (this host,
 * public SDK), we fall back to NSObject<MTLDevice> but keep the private SPI
 * selectors compiled.
 */
#ifndef NAVI3_USE_PRIVATE_MTL_DEVICE
# define NAVI3_USE_PRIVATE_MTL_DEVICE 1
#endif

#if defined(NAVI3_USE_PRIVATE_MTL_DEVICE)

/* Option A (preferred when present): IOGPU private device base. */
# if __has_include(<IOGPU/IOGPUMetalDevice.h>)
#  import <IOGPU/IOGPUMetalDevice.h>
#  define NAVI3_METAL_BASE_CLASS IOGPUMetalDevice
#  define NAVI3_METAL_BASE_AVAILABLE 1

/* Option B: Metal private _MTLDevice base. */
# elif __has_include(<Metal/MTLDevice_Private.h>)
#  import <Metal/MTLDevice_Private.h>
#  define NAVI3_METAL_BASE_CLASS _MTLDevice
#  define NAVI3_METAL_BASE_AVAILABLE 1

/* Option C: manual forward declaration when headers are not packaged.
 * We still compile as NSObject<MTLDevice> for public SDK builds, but the
 * selectors below remain available for runtime dispatch/probing on target macOS.
 */
# else
#  ifdef __APPLE__
#   warning "NAVI3_USE_PRIVATE_MTL_DEVICE defined but no private Metal/IOGPU headers found; falling back to NSObject<MTLDevice>. Install matching KDK for hardware bring-up."
#  endif
#  define NAVI3_METAL_BASE_CLASS NSObject
#  define NAVI3_METAL_BASE_AVAILABLE 0
# endif

#else
# define NAVI3_METAL_BASE_CLASS NSObject
# define NAVI3_METAL_BASE_AVAILABLE 0
#endif

#if NAVI3_METAL_BASE_AVAILABLE
@interface Navi3MetalDevice : NAVI3_METAL_BASE_CLASS
#else
@interface Navi3MetalDevice : NSObject <MTLDevice>
#endif

@property (nonatomic, assign, readonly) void * _Nullable dextHandle;
@property (nonatomic, assign, readonly, nullable) void *vulkanHandle;
@property (nonatomic, assign, readonly) io_service_t acceleratorPort;
@property (nonatomic, strong, readonly) NSMutableDictionary *deviceUserDictionary;

// Existing standalone initializer (kept for tests / non-plugin use).
- (instancetype)initWithDextHandle:(void * _Nullable)handle;

// Metal plugin loader entry point.
// TODO: verify exact selector/signature on target macOS. Common forms seen:
//   - (instancetype)initWithAcceleratorPort:(io_service_t)port;                 // common
//   - (instancetype)initWithAcceleratorPort:(mach_port_t)port;                  // equivalent typedef
//   - (instancetype)initWithAcceleratorService:(io_service_t)service;            // less common
// Check with:
//   class-dump -C IOGPUMetalDevice /System/Library/PrivateFrameworks/IOGPU.framework/IOGPU
//   class-dump /System/Library/Extensions/AMDRadeonX6000MTLDriver.bundle/AMDRadeonX6000MTLDriver
- (instancetype)initWithAcceleratorPort:(io_service_t)port;

// IOSurface texture import (public Metal API; also used by WindowServer paths).
- (nullable id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                          iosurface:(IOSurfaceRef)iosurface
                                              plane:(NSUInteger)plane;

// Private SPI variant seen on macOS Metal stacks (WindowServer / CoreAnimation).
- (nullable id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                          iosurface:(IOSurfaceRef)iosurface
                                              plane:(NSUInteger)plane
                                            options:(MTLResourceOptions)options;

// Linear/system-memory texture path used by WindowServer / display compositing.
// TODO: verify exact signature against target macOS Metal.framework headers / class-dump.
- (nullable id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                                   offset:(NSUInteger)offset
                                              bytesPerRow:(NSUInteger)bytesPerRow
                                            bytesPerImage:(NSUInteger)bytesPerImage;

- (nullable id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)descriptor
                                                   offset:(NSUInteger)offset
                                              bytesPerRow:(NSUInteger)bytesPerRow;

// IOSurface-backed buffer (private SPI on many macOS versions; required by WS).
// TODO: verify signature on target macOS:
- (nullable id<MTLBuffer>)newBufferWithIOSurface:(IOSurfaceRef)iosurface
                                         options:(MTLResourceOptions)options;

// Internal texture view helper.
- (nullable id<MTLTexture>)newTextureViewFrom:(Navi3MetalTexture *)parent
                                   descriptor:(MTLTextureDescriptor *)descriptor;

@end

@class Navi3MetalRayTracingPipeline;
@class Navi3MetalFunction;
@interface Navi3MetalDevice (Navi3RayTracing)
/* Navi3 extension: create RT pipeline from compiled shader functions. */
- (nullable Navi3MetalRayTracingPipeline *)newRayTracingPipelineWithRaygenFunction:(Navi3MetalFunction *)raygen
                                                                       missFunction:(nullable Navi3MetalFunction *)miss
                                                                closestHitFunction:(nullable Navi3MetalFunction *)closestHit
                                                                   anyHitFunction:(nullable Navi3MetalFunction *)anyHit
                                                             intersectionFunction:(nullable Navi3MetalFunction *)intersection
                                                                  callableFunction:(nullable Navi3MetalFunction *)callable
                                                                 maxRecursionDepth:(uint32_t)maxRecursionDepth
                                                                             error:(NSError * _Nullable * _Nullable)error;
@end

NS_ASSUME_NONNULL_END