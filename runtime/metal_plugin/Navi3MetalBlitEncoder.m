#import "Navi3MetalBlitEncoder.h"
#import "Navi3MetalCommandBuffer.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalFFI.h"

static inline void *bufHandle(id<MTLBuffer> b) { return [b isKindOfClass:[Navi3MetalBuffer class]] ? ((Navi3MetalBuffer *)b).handle : NULL; }
static inline void *texHandle(id<MTLTexture> t) { return [t isKindOfClass:[Navi3MetalTexture class]] ? ((Navi3MetalTexture *)t).handle : NULL; }

@implementation Navi3MetalBlitEncoder { Navi3MetalCommandBuffer *_cb; BOOL _ended; }
- (instancetype)initWithCommandBuffer:(Navi3MetalCommandBuffer *)cb { if((self=[super init])) _cb=cb; return self; }
- (id<MTLDevice>)device { return (id)_cb.device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (void)endEncoding { if(!_ended){ _ended=YES; navi3_cmd_end_encoding(_cb.handle);} }
- (void)insertDebugSignpost:(NSString *)string { (void)string; }
- (void)pushDebugGroup:(NSString *)string { (void)string; }
- (void)popDebugGroup { }
- (void)synchronizeResource:(id<MTLResource>)resource { (void)resource; }
- (void)synchronizeTexture:(id<MTLTexture>)texture slice:(NSUInteger)slice level:(NSUInteger)level { (void)texture; (void)slice; (void)level; }
- (void)copyFromTexture:(id<MTLTexture>)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize toTexture:(id<MTLTexture>)destinationTexture destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel destinationOrigin:(MTLOrigin)destinationOrigin {
    navi3_cmd_copy_texture(_cb.handle, texHandle(sourceTexture), (uint32_t)sourceSlice, (uint32_t)sourceLevel, (uint32_t)sourceOrigin.x,(uint32_t)sourceOrigin.y,(uint32_t)sourceOrigin.z, (uint32_t)sourceSize.width,(uint32_t)sourceSize.height,(uint32_t)sourceSize.depth,
        texHandle(destinationTexture), (uint32_t)destinationSlice, (uint32_t)destinationLevel, (uint32_t)destinationOrigin.x,(uint32_t)destinationOrigin.y,(uint32_t)destinationOrigin.z);
}
- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer sourceOffset:(NSUInteger)sourceOffset sourceBytesPerRow:(NSUInteger)sourceBytesPerRow sourceBytesPerImage:(NSUInteger)sourceBytesPerImage sourceSize:(MTLSize)sourceSize toTexture:(id<MTLTexture>)destinationTexture destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel destinationOrigin:(MTLOrigin)destinationOrigin {
    navi3_cmd_copy_buffer_to_texture(_cb.handle, bufHandle(sourceBuffer), (uint64_t)sourceOffset, (uint64_t)sourceBytesPerRow, (uint64_t)sourceBytesPerImage, (uint32_t)sourceSize.width,(uint32_t)sourceSize.height,(uint32_t)sourceSize.depth, texHandle(destinationTexture), (uint32_t)destinationSlice,(uint32_t)destinationLevel,(uint32_t)destinationOrigin.x,(uint32_t)destinationOrigin.y,(uint32_t)destinationOrigin.z);
}
- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer sourceOffset:(NSUInteger)sourceOffset sourceBytesPerRow:(NSUInteger)sourceBytesPerRow sourceBytesPerImage:(NSUInteger)sourceBytesPerImage sourceSize:(MTLSize)sourceSize toTexture:(id<MTLTexture>)destinationTexture destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel destinationOrigin:(MTLOrigin)destinationOrigin options:(MTLBlitOption)options {
    (void)options; [self copyFromBuffer:sourceBuffer sourceOffset:sourceOffset sourceBytesPerRow:sourceBytesPerRow sourceBytesPerImage:sourceBytesPerImage sourceSize:sourceSize toTexture:destinationTexture destinationSlice:destinationSlice destinationLevel:destinationLevel destinationOrigin:destinationOrigin];
}
- (void)copyFromTexture:(id<MTLTexture>)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize toBuffer:(id<MTLBuffer>)destinationBuffer destinationOffset:(NSUInteger)destinationOffset destinationBytesPerRow:(NSUInteger)destinationBytesPerRow destinationBytesPerImage:(NSUInteger)destinationBytesPerImage {
    navi3_cmd_copy_texture_to_buffer(_cb.handle, texHandle(sourceTexture), (uint32_t)sourceSlice, (uint32_t)sourceLevel, (uint32_t)sourceOrigin.x,(uint32_t)sourceOrigin.y,(uint32_t)sourceOrigin.z, (uint32_t)sourceSize.width,(uint32_t)sourceSize.height,(uint32_t)sourceSize.depth, bufHandle(destinationBuffer), (uint64_t)destinationOffset, (uint64_t)destinationBytesPerRow, (uint64_t)destinationBytesPerImage);
}
- (void)copyFromTexture:(id<MTLTexture>)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel sourceOrigin:(MTLOrigin)sourceOrigin sourceSize:(MTLSize)sourceSize toBuffer:(id<MTLBuffer>)destinationBuffer destinationOffset:(NSUInteger)destinationOffset destinationBytesPerRow:(NSUInteger)destinationBytesPerRow destinationBytesPerImage:(NSUInteger)destinationBytesPerImage options:(MTLBlitOption)options {
    (void)options; [self copyFromTexture:sourceTexture sourceSlice:sourceSlice sourceLevel:sourceLevel sourceOrigin:sourceOrigin sourceSize:sourceSize toBuffer:destinationBuffer destinationOffset:destinationOffset destinationBytesPerRow:destinationBytesPerRow destinationBytesPerImage:destinationBytesPerImage];
}
- (void)generateMipmapsForTexture:(id<MTLTexture>)texture { navi3_cmd_generate_mipmaps(_cb.handle, texHandle(texture)); }
- (void)fillBuffer:(id<MTLBuffer>)buffer range:(NSRange)range value:(uint8_t)value { navi3_cmd_fill_buffer(_cb.handle, bufHandle(buffer), (uint64_t)range.location, (uint64_t)range.length, (uint32_t)value); }
- (void)copyFromTexture:(id<MTLTexture>)sourceTexture sourceSlice:(NSUInteger)sourceSlice sourceLevel:(NSUInteger)sourceLevel toTexture:(id<MTLTexture>)destinationTexture destinationSlice:(NSUInteger)destinationSlice destinationLevel:(NSUInteger)destinationLevel sliceCount:(NSUInteger)sliceCount levelCount:(NSUInteger)levelCount {
    MTLOrigin o={0,0,0}; MTLSize s={sourceTexture.width>>sourceLevel, MAX(1,sourceTexture.height>>sourceLevel), 1};
    for(NSUInteger l=0;l<levelCount;l++) for(NSUInteger sl=0; sl<sliceCount; sl++) [self copyFromTexture:sourceTexture sourceSlice:sourceSlice+sl sourceLevel:sourceLevel+l sourceOrigin:o sourceSize:s toTexture:destinationTexture destinationSlice:destinationSlice+sl destinationLevel:destinationLevel+l destinationOrigin:o];
}
- (void)copyFromTexture:(id<MTLTexture>)sourceTexture toTexture:(id<MTLTexture>)destinationTexture {
    MTLOrigin o={0,0,0}; MTLSize s={sourceTexture.width,sourceTexture.height,sourceTexture.depth};
    [self copyFromTexture:sourceTexture sourceSlice:0 sourceLevel:0 sourceOrigin:o sourceSize:s toTexture:destinationTexture destinationSlice:0 destinationLevel:0 destinationOrigin:o];
}
- (void)copyFromBuffer:(id<MTLBuffer>)sourceBuffer sourceOffset:(NSUInteger)sourceOffset toBuffer:(id<MTLBuffer>)destinationBuffer destinationOffset:(NSUInteger)destinationOffset size:(NSUInteger)size {
    navi3_cmd_copy_buffer(_cb.handle, bufHandle(sourceBuffer), (uint64_t)sourceOffset, bufHandle(destinationBuffer), (uint64_t)destinationOffset, (uint64_t)size);
}
- (void)updateFence:(id<MTLFence>)fence { (void)fence; }
- (void)waitForFence:(id<MTLFence>)fence { (void)fence; }
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)texture { (void)texture; }
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)texture slice:(NSUInteger)slice level:(NSUInteger)level { (void)texture;(void)slice;(void)level; }
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)texture { (void)texture; }
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)texture slice:(NSUInteger)slice level:(NSUInteger)level { (void)texture;(void)slice;(void)level; }
- (void)resetCommandsInBuffer:(id<MTLIndirectCommandBuffer>)buffer withRange:(NSRange)range { (void)buffer;(void)range; }
- (void)copyIndirectCommandBuffer:(id<MTLIndirectCommandBuffer>)source sourceRange:(NSRange)sourceRange destination:(id<MTLIndirectCommandBuffer>)destination destinationIndex:(NSUInteger)destinationIndex { (void)source;(void)sourceRange;(void)destination;(void)destinationIndex; }
- (void)optimizeIndirectCommandBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandBuffer withRange:(NSRange)range { (void)indirectCommandBuffer;(void)range; }
- (void)sampleCountersInBuffer:(id<MTLCounterSampleBuffer>)sampleBuffer atSampleIndex:(NSUInteger)sampleIndex withBarrier:(BOOL)barrier { (void)sampleBuffer;(void)sampleIndex;(void)barrier; }
- (void)resolveCounters:(id<MTLCounterSampleBuffer>)sampleBuffer inRange:(NSRange)range destinationBuffer:(id<MTLBuffer>)destinationBuffer destinationOffset:(NSUInteger)destinationOffset { (void)sampleBuffer;(void)range;(void)destinationBuffer;(void)destinationOffset; }
@end
