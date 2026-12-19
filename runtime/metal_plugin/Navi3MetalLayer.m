#import "Navi3MetalLayer.h"
#import "Navi3MetalDrawable.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

#import <dispatch/dispatch.h>

static inline NSUInteger Navi3BytesPerRow(MTLPixelFormat fmt, NSUInteger width) {
    NSUInteger bpp = 4;
    switch ((uint32_t)fmt) {
        case 115 /* RGBA16Float */:
        case 110 /* RGBA16Unorm */:
        case 112 /* RGBA16Snorm */:
        case 113 /* RGBA16Uint */:
        case 114 /* RGBA16Sint */: bpp = 8; break;
        case 125 /* RGBA32Float */:
        case 123 /* RGBA32Uint */:
        case 124 /* RGBA32Sint */: bpp = 16; break;
        case 105 /* RG32Float */:
        case 103 /* RG32Uint */:
        case 104 /* RG32Sint */:
        case 60  /* RG16Float */:
        case 62  /* RG16Uint */:
        case 63  /* RG16Sint */: bpp = 8; break;
        case 55  /* R32Float */:
        case 53  /* R32Uint */:
        case 54  /* R32Sint */:
        case 252 /* Depth32Float */: bpp = 4; break;
        default: bpp = 4; break;
    }
    return width * bpp;
}

@interface Navi3DrawableBacking : NSObject
@property (nonatomic, strong) Navi3MetalTexture *texture;
@property (nonatomic, assign) IOSurfaceRef iosurface;
@property (nonatomic, assign) NSUInteger width;
@property (nonatomic, assign) NSUInteger height;
@property (nonatomic, assign) MTLPixelFormat format;
@end

@implementation Navi3DrawableBacking
- (void)dealloc {
    if (_iosurface) { CFRelease(_iosurface); _iosurface = NULL; }
}
@end

@interface Navi3MetalDrawable (Navi3Internal)
- (void)_markPresented;
@end

@interface Navi3MetalLayer ()
@property (nonatomic, strong, nullable) Navi3MetalDrawable *currentDrawable;
@property (nonatomic, assign, nullable) IOSurfaceRef currentIOSurface;
@end

@implementation Navi3MetalLayer {
    NSMutableArray<Navi3DrawableBacking *> *_allBackings;
    NSMutableArray<Navi3DrawableBacking *> *_availableBackings;
    NSUInteger _nextDrawableID;
    BOOL _needsPoolRebuild;
    NSObject *_lock;
}

- (instancetype)init {
    if ((self = [super init])) { [self _commonInit]; }
    return self;
}

- (instancetype)initWithLayer:(id)layer {
    if ((self = [super initWithLayer:layer])) {
        [self _commonInit];
        if ([layer isKindOfClass:[Navi3MetalLayer class]]) {
            Navi3MetalLayer *other = (Navi3MetalLayer *)layer;
            _device = other.device;
            _pixelFormat = other.pixelFormat;
            _drawableSize = other.drawableSize;
            _framebufferOnly = other.framebufferOnly;
            _maximumDrawableCount = other.maximumDrawableCount;
            _presentsWithTransaction = other.presentsWithTransaction;
            _displaySyncEnabled = other.displaySyncEnabled;
            _presentMode = other.presentMode;
            _scanoutSink = other.scanoutSink;
            _scanoutHandler = [other.scanoutHandler copy];
        }
    }
    return self;
}

- (void)_commonInit {
    _lock = [[NSObject alloc] init];
    _allBackings = [NSMutableArray array];
    _availableBackings = [NSMutableArray array];
    _pixelFormat = MTLPixelFormatBGRA8Unorm;
    _maximumDrawableCount = 3;
    _framebufferOnly = NO; // readback needed for IOSurface scanout
    _displaySyncEnabled = YES;
    _allowsNextDrawableTimeout = YES;
    _presentMode = Navi3PresentModeIOSurfaceAndScanout;
    _nextDrawableID = 1;
    _needsPoolRebuild = YES;
    self.opaque = YES;
}

- (void)dealloc {
    if (_currentIOSurface) { CFRelease(_currentIOSurface); _currentIOSurface = NULL; }
}

- (void)setDevice:(id<MTLDevice>)device {
    @synchronized (_lock) {
        if (_device != device) { _device = device; _needsPoolRebuild = YES; }
    }
}
- (void)setPixelFormat:(MTLPixelFormat)pixelFormat {
    @synchronized (_lock) {
        if (_pixelFormat != pixelFormat) { _pixelFormat = pixelFormat; _needsPoolRebuild = YES; }
    }
}
- (void)setDrawableSize:(CGSize)drawableSize {
    @synchronized (_lock) {
        if (!CGSizeEqualToSize(_drawableSize, drawableSize)) { _drawableSize = drawableSize; _needsPoolRebuild = YES; }
    }
}
- (void)setMaximumDrawableCount:(NSUInteger)maximumDrawableCount {
    if (maximumDrawableCount < 1) maximumDrawableCount = 1;
    if (maximumDrawableCount > 3) maximumDrawableCount = 3;
    @synchronized (_lock) {
        if (_maximumDrawableCount != maximumDrawableCount) { _maximumDrawableCount = maximumDrawableCount; _needsPoolRebuild = YES; }
    }
}

- (void)invalidateDrawablePool {
    @synchronized (_lock) {
        _needsPoolRebuild = YES;
        [_availableBackings removeAllObjects];
        [_allBackings removeAllObjects];
    }
}

- (CGSize)_effectiveDrawableSize {
    CGSize size = _drawableSize;
    if (size.width <= 0 || size.height <= 0) {
        CGRect b = self.bounds;
        CGFloat scale = self.contentsScale > 0 ? self.contentsScale : 1.0;
        size = CGSizeMake(ceil(b.size.width * scale), ceil(b.size.height * scale));
    }
    if (size.width < 1) size.width = 1;
    if (size.height < 1) size.height = 1;
    return size;
}

- (nullable IOSurfaceRef)_createIOSurfaceWidth:(NSUInteger)width height:(NSUInteger)height pixelFormat:(MTLPixelFormat)pixelFormat {
    NSUInteger bpr = Navi3BytesPerRow(pixelFormat, width);
    NSDictionary *props = @{
        (id)kIOSurfaceWidth: @(width),
        (id)kIOSurfaceHeight: @(height),
        (id)kIOSurfaceBytesPerElement: @(4),
        (id)kIOSurfaceBytesPerRow: @(bpr),
        (id)kIOSurfaceAllocSize: @(bpr * height),
        (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA'),
    };
    return IOSurfaceCreate((__bridge CFDictionaryRef)props); // caller owns (+1)
}

- (void)_rebuildPoolLockedWithDevice:(Navi3MetalDevice *)dev size:(CGSize)size {
    [_availableBackings removeAllObjects];
    [_allBackings removeAllObjects];

    NSUInteger width = (NSUInteger)size.width;
    NSUInteger height = (NSUInteger)size.height;
    for (NSUInteger i = 0; i < _maximumDrawableCount; i++) {
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:_pixelFormat
                                                                                        width:width
                                                                                       height:height
                                                                                    mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        desc.storageMode = MTLStorageModeShared;

        IOSurfaceRef surface = [self _createIOSurfaceWidth:width height:height pixelFormat:_pixelFormat];
        Navi3MetalTexture *tex = nil;

        // Prefer zero-copy: import IOSurface as a Vulkan image when supported.
        if (surface && dev.vulkanHandle) {
            Navi3TextureDesc td = {0};
            td.texture_type = 2; // 2D
            td.pixel_format = (uint32_t)_pixelFormat;
            td.width = (uint32_t)width;
            td.height = (uint32_t)height;
            td.depth = 1;
            td.mipmap_level_count = 1;
            td.sample_count = 1;
            td.array_length = 1;
            td.usage = (uint32_t)(MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
            td.storage_mode = (uint32_t)MTLStorageModeShared;
            td.swizzle_r = 0; td.swizzle_g = 0; td.swizzle_b = 0; td.swizzle_a = 0;
            void *handle = navi3_texture_create_from_iosurface(dev.vulkanHandle, &td, surface, 0);
            if (handle) {
                tex = [[Navi3MetalTexture alloc] initWithHandle:handle device:dev descriptor:desc iosurface:surface plane:0];
            }
        }

        // Fallback: regular Vulkan texture + CPU readback into IOSurface on present.
        if (!tex) {
            tex = (Navi3MetalTexture *)[dev newTextureWithDescriptor:desc];
            if (!tex) { if (surface) { CFRelease(surface); } continue; }
            [tex _setIOSurface:surface]; // retains
        }

        Navi3DrawableBacking *b = [[Navi3DrawableBacking alloc] init];
        b.texture = tex;
        b.iosurface = surface; // transfer ownership (+1 from create)
        b.width = width;
        b.height = height;
        b.format = _pixelFormat;
        [_allBackings addObject:b];
        [_availableBackings addObject:b];
    }

    _needsPoolRebuild = (_allBackings.count == 0);
}

- (nullable id<CAMetalDrawable>)nextDrawable {
    @synchronized (_lock) {
        if (![_device isKindOfClass:[Navi3MetalDevice class]]) return nil;
        Navi3MetalDevice *dev = (Navi3MetalDevice *)_device;
        if (!dev.vulkanHandle) return nil;

        CGSize size = [self _effectiveDrawableSize];
        if (_needsPoolRebuild || _allBackings.count == 0 || (NSUInteger)size.width != ((Navi3DrawableBacking *)_allBackings.firstObject).width || (NSUInteger)size.height != ((Navi3DrawableBacking *)_allBackings.firstObject).height) {
            _drawableSize = size;
            [self _rebuildPoolLockedWithDevice:dev size:size];
        }
        if (_availableBackings.count == 0) return nil;

        Navi3DrawableBacking *backing = _availableBackings.firstObject;
        [_availableBackings removeObjectAtIndex:0];

        Navi3MetalDrawable *drawable = [[Navi3MetalDrawable alloc] initWithLayer:self
                                                                          device:dev
                                                                         texture:backing.texture
                                                                       iosurface:backing.iosurface
                                                                      drawableID:_nextDrawableID++];
        // Associate backing via objc association-like simple mechanism: store on drawable as texture is unique per backing.
        return drawable;
    }
}

- (void)_presentDrawable:(Navi3MetalDrawable *)drawable
   afterMinimumDuration:(CFTimeInterval)duration
                  atTime:(CFTimeInterval)atTime {
    if (!drawable) return;
    if (duration > 0 || atTime > 0) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
            if (atTime > 0) {
                CFTimeInterval now = CFAbsoluteTimeGetCurrent();
                if (atTime > now) [NSThread sleepForTimeInterval:atTime - now];
            } else if (duration > 0) {
                [NSThread sleepForTimeInterval:duration];
            }
            [self _presentDrawableNow:drawable];
        });
        return;
    }
    [self _presentDrawableNow:drawable];
}

- (void)_presentDrawableNow:(Navi3MetalDrawable *)drawable {
    Navi3MetalTexture *tex = drawable.navi3Texture;
    IOSurfaceRef surface = drawable.iosurface;
    Navi3MetalDevice *dev = (Navi3MetalDevice *)_device;

    NSUInteger width = tex ? tex.width : 0;
    NSUInteger height = tex ? tex.height : 0;
    MTLPixelFormat fmt = tex ? tex.pixelFormat : _pixelFormat;
    NSUInteger bpr = Navi3BytesPerRow(fmt, width);

    // Copy rendered GPU texture into IOSurface for scanout / standalone display.
    // If the texture was imported from the IOSurface (zero-copy), the GPU already
    // rendered into the IOSurface memory and no readback is needed.
    BOOL zeroCopy = (tex && tex.handle && navi3_texture_is_iosurface_backed(tex.handle)) ? YES : NO;
    if (!zeroCopy && surface && tex && width > 0 && height > 0) {
        IOSurfaceLock(surface, 0, NULL);
        void *base = IOSurfaceGetBaseAddress(surface);
        size_t surfBpr = IOSurfaceGetBytesPerRow(surface);
        size_t surfAlloc = IOSurfaceGetAllocSize(surface);
        if (base && surfBpr > 0 && surfAlloc >= surfBpr * height) {
            size_t tight = (size_t)bpr * (size_t)height;
            void *tmp = malloc(tight);
            if (tmp) {
                MTLRegion region = MTLRegionMake2D(0, 0, width, height);
                [tex getBytes:tmp bytesPerRow:bpr fromRegion:region mipmapLevel:0];
                size_t copyBpr = (size_t)bpr < surfBpr ? (size_t)bpr : surfBpr;
                for (NSUInteger y = 0; y < height; y++) {
                    memcpy((uint8_t *)base + y * surfBpr, (uint8_t *)tmp + y * bpr, copyBpr);
                }
                free(tmp);
            }
        }
        IOSurfaceUnlock(surface, 0, NULL);
    } else if (zeroCopy && surface) {
        // Ensure GPU work is visible before publishing the IOSurface.
        // navi3_cmdbuf_commit already waited; for explicit sync, the caller can
        // use waitUntilCompleted. Keep a lightweight barrier here.
        IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL);
        IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    }

    if (_presentMode == Navi3PresentModeIOSurfaceContents || _presentMode == Navi3PresentModeIOSurfaceAndScanout) {
        if (surface) {
            CFRetain(surface);
            dispatch_async(dispatch_get_main_queue(), ^{
                self.contents = (__bridge id)surface;
                [self setNeedsDisplay];
                CFRelease(surface);
            });
        }
    }

    if (_presentMode == Navi3PresentModeScanoutOnly || _presentMode == Navi3PresentModeIOSurfaceAndScanout) {
        id<Navi3MetalScanoutSink> sink = _scanoutSink;
        if ([sink respondsToSelector:@selector(navi3PresentDrawable:iosurface:pixels:bytesPerRow:width:height:pixelFormat:)]) {
            void *pixels = NULL;
            if (surface) { IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL); pixels = IOSurfaceGetBaseAddress(surface); }
            [sink navi3PresentDrawable:drawable iosurface:surface pixels:pixels bytesPerRow:bpr width:width height:height pixelFormat:fmt];
            if (surface) IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
        }
        if (_scanoutHandler) {
            _scanoutHandler(drawable, surface, width, height, bpr);
        }
    }

    @synchronized (_lock) {
        if (_currentIOSurface != surface) {
            if (_currentIOSurface) CFRelease(_currentIOSurface);
            _currentIOSurface = surface;
            if (_currentIOSurface) CFRetain(_currentIOSurface);
        }
        _currentDrawable = drawable;
    }

    [drawable _markPresented];

    // Recycle backing store.
    @synchronized (_lock) {
        for (Navi3DrawableBacking *b in _allBackings) {
            if (b.texture == tex) {
                if (![_availableBackings containsObject:b]) [_availableBackings addObject:b];
                break;
            }
        }
    }
}

@end
