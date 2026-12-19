#import "Navi3MetalDrawable.h"
#import "Navi3MetalLayer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

#import <dispatch/dispatch.h>

@implementation Navi3MetalDrawable {
    NSMutableArray<void (^)(id<MTLDrawable>)> *_presentedHandlers;
    CFTimeInterval _requestedPresentTime;
    BOOL _presentScheduled;
    NSUInteger _drawableID;
}

- (instancetype)initWithLayer:(Navi3MetalLayer *)layer
                       device:(Navi3MetalDevice *)device
                      texture:(Navi3MetalTexture *)texture
                    iosurface:(nullable IOSurfaceRef)iosurface
                   drawableID:(NSUInteger)drawableID {
    if ((self = [super init])) {
        _layer = layer;
        _navi3Texture = texture;
        _texture = (id<MTLTexture>)texture;
        _drawableID = drawableID;
        _iosurface = iosurface;
        if (_iosurface) CFRetain(_iosurface);
        _presentedHandlers = [NSMutableArray array];
        _presentedTime = 0;
        _presented = NO;
    }
    (void)device;
    return self;
}

- (void)dealloc {
    if (_iosurface) {
        CFRelease(_iosurface);
        _iosurface = NULL;
    }
}

- (NSUInteger)drawableID { return _drawableID; }

- (void)present {
    [self presentAtTime:0];
}

- (void)presentAtTime:(CFTimeInterval)presentationTime {
    _requestedPresentTime = presentationTime;
    [self doPresentWithMinimumDuration:0 atTime:presentationTime];
}

- (void)presentAfterMinimumDuration:(CFTimeInterval)duration {
    [self doPresentWithMinimumDuration:duration atTime:0];
}

- (void)doPresentWithMinimumDuration:(CFTimeInterval)duration atTime:(CFTimeInterval)atTime {
    if (_presentScheduled) return;
    _presentScheduled = YES;
    Navi3MetalLayer *layer = _layer;
    if (layer) {
        [layer _presentDrawable:self afterMinimumDuration:duration atTime:atTime];
    } else {
        [self _markPresented];
    }
}

- (void)addPresentedHandler:(void (^)(id<MTLDrawable>))block {
    if (!block) return;
    @synchronized (self) {
        if (_presented) {
            block(self);
            return;
        }
        [_presentedHandlers addObject:[block copy]];
    }
}

- (void)_markPresented {
    NSArray<void (^)(id<MTLDrawable>)> *handlers = nil;
    @synchronized (self) {
        if (_presented) return;
        _presented = YES;
        _presentedTime = CFAbsoluteTimeGetCurrent();
        handlers = [_presentedHandlers copy];
        [_presentedHandlers removeAllObjects];
    }
    for (void (^h)(id<MTLDrawable>) in handlers) {
        h(self);
    }
}

@end
