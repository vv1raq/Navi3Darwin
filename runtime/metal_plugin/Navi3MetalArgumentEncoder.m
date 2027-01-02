#import "Navi3MetalArgumentEncoder.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalBuffer.h"
#import "Navi3MetalTexture.h"
#import "Navi3MetalSampler.h"
#import "Navi3MetalFFI.h"

/*
 * Tier 2 argument buffer layout (deterministic, Vulkan-bridge friendly):
 * Each argument is encoded as a 32-byte slot:
 *   uint64_t kind   (0=buffer,1=texture,2=sampler,3=constant,4=argumentBuffer)
 *   uint64_t value  (runtime handle / inline constant bits)
 *   uint64_t offset (buffer offset / constant byte offset)
 *   uint64_t length (buffer length / constant byte length)
 *
 * The buffer is host-visible and can be decoded by the runtime when bound via
 * navi3_cmd_bind_argument_buffer (Tier 2 materialization path). Slots are also
 * directly writable by the CPU encoder (Tier 1-compatible layout).
 */
typedef struct Navi3ArgSlot {
    uint64_t kind;
    uint64_t value;
    uint64_t offset;
    uint64_t length;
} Navi3ArgSlot;

@implementation Navi3MetalArgumentEncoder {
    id<MTLBuffer> _buffer;
    NSUInteger _offset;
    Navi3ArgSlot *_slots;
}
- (instancetype)initWithDevice:(Navi3MetalDevice *)device arguments:(NSArray<MTLArgumentDescriptor *> *)arguments {
    if ((self = [super init])) {
        _navi3Device = device;
        _arguments = [arguments copy] ?: @[];
        _alignment = 256;
        NSUInteger count = 1;
        for (MTLArgumentDescriptor *arg in _arguments) {
            NSUInteger length = MAX(1, arg.arrayLength);
            if (arg.index >= 256 || length > 256 - arg.index) return nil;
            count = MAX(count, arg.index + length);
        }
        _encodedLength = sizeof(Navi3ArgSlot) * count;
    }
    return self;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (void)setArgumentBuffer:(id<MTLBuffer>)argumentBuffer offset:(NSUInteger)offset {
    _buffer = argumentBuffer;
    _offset = offset;
    if ([argumentBuffer isKindOfClass:[Navi3MetalBuffer class]]) {
        uint8_t *base = (uint8_t *)[(Navi3MetalBuffer *)argumentBuffer contents];
        _slots = base && offset <= argumentBuffer.length && _encodedLength <= argumentBuffer.length - offset
            && offset % _Alignof(Navi3ArgSlot) == 0 ? (Navi3ArgSlot *)(base + offset) : NULL;
    } else {
        _slots = NULL;
    }
}
- (void)setArgumentBuffer:(id<MTLBuffer>)argumentBuffer startOffset:(NSUInteger)startOffset arrayElement:(NSUInteger)arrayElement {
    if (arrayElement > (NSUIntegerMax - startOffset) / _encodedLength) { _slots = NULL; return; }
    [self setArgumentBuffer:argumentBuffer offset:startOffset + arrayElement * _encodedLength];
}

- (void)writeSlot:(Navi3ArgSlot)s atIndex:(NSUInteger)index {
    if (!_slots || index >= _encodedLength / sizeof(Navi3ArgSlot)) return;
    _slots[index] = s;
    navi3_buffer_set_argument(((Navi3MetalBuffer *)_buffer).handle,
        _offset + index * sizeof(Navi3ArgSlot), (uint32_t)s.kind, (void *)(uintptr_t)s.value, s.offset);
}

- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    Navi3ArgSlot s = {0, 0, (uint64_t)offset, 0};
    if ([buffer isKindOfClass:[Navi3MetalBuffer class]]) {
        Navi3MetalBuffer *b = (Navi3MetalBuffer *)buffer;
        s.kind = 0;
        s.value = (uint64_t)(uintptr_t)b.handle;
        s.length = offset <= b.length ? b.length - offset : 0;
    }
    [self writeSlot:s atIndex:index];
}
- (void)setBuffers:(const id<MTLBuffer> __nullable *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)range {
    for (NSUInteger i = 0; i < range.length; i++)
        [self setBuffer:buffers?buffers[i]:nil offset:offsets?offsets[i]:0 atIndex:range.location + i];
}
- (void)setTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index {
    Navi3ArgSlot s = {1, 0, 0, 0};
    if ([texture isKindOfClass:[Navi3MetalTexture class]]) s.value = (uint64_t)(uintptr_t)((Navi3MetalTexture *)texture).handle;
    [self writeSlot:s atIndex:index];
}
- (void)setTextures:(const id<MTLTexture> __nullable *)textures withRange:(NSRange)range {
    for (NSUInteger i = 0; i < range.length; i++) [self setTexture:textures?textures[i]:nil atIndex:range.location + i];
}
- (void)setSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index {
    Navi3ArgSlot s = {2, 0, 0, 0};
    if ([sampler isKindOfClass:[Navi3MetalSampler class]]) s.value = (uint64_t)(uintptr_t)((Navi3MetalSampler *)sampler).handle;
    [self writeSlot:s atIndex:index];
}
- (void)setSamplerStates:(const id<MTLSamplerState> __nullable *)samplers withRange:(NSRange)range {
    for (NSUInteger i = 0; i < range.length; i++) [self setSamplerState:samplers?samplers[i]:nil atIndex:range.location + i];
}
- (void *)constantDataAtIndex:(NSUInteger)index {
    if (!_slots || index >= _encodedLength / sizeof(Navi3ArgSlot)) return NULL;
    navi3_buffer_set_argument(((Navi3MetalBuffer *)_buffer).handle,
        _offset + index * sizeof(Navi3ArgSlot), 3, NULL, 0);
    // Expose the value/offset area as constant storage.
    return (void *)&_slots[index].value;
}
- (NSUInteger)encodedLengthForBufferAtIndex:(NSUInteger)index { (void)index; return sizeof(Navi3ArgSlot); }
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)pipeline atIndex:(NSUInteger)index { (void)pipeline; (void)index; }
- (void)setRenderPipelineStates:(const id<MTLRenderPipelineState> __nullable *)pipelines withRange:(NSRange)range { (void)pipelines; (void)range; }
- (void)setComputePipelineState:(id<MTLComputePipelineState>)pipeline atIndex:(NSUInteger)index { (void)pipeline; (void)index; }
- (void)setComputePipelineStates:(const id<MTLComputePipelineState> __nullable *)pipelines withRange:(NSRange)range { (void)pipelines; (void)range; }
- (void)setIndirectCommandBuffer:(id<MTLIndirectCommandBuffer>)indirectCommandBuffer atIndex:(NSUInteger)index { (void)indirectCommandBuffer; (void)index; }
- (void)setIndirectCommandBuffers:(const id<MTLIndirectCommandBuffer> __nullable *)buffers withRange:(NSRange)range { (void)buffers; (void)range; }
- (void)setAccelerationStructure:(id<MTLAccelerationStructure>)accelerationStructure atIndex:(NSUInteger)index { (void)accelerationStructure; (void)index; }
- (id<MTLArgumentEncoder>)newArgumentEncoderForBufferAtIndex:(NSUInteger)index { (void)index; return nil; }
- (void)setVisibleFunctionTable:(id<MTLVisibleFunctionTable>)visibleFunctionTable atIndex:(NSUInteger)index { (void)visibleFunctionTable; (void)index; }
- (void)setVisibleFunctionTables:(const id<MTLVisibleFunctionTable> __nullable *)visibleFunctionTables withRange:(NSRange)range { (void)visibleFunctionTables; (void)range; }
- (void)setIntersectionFunctionTable:(id<MTLIntersectionFunctionTable>)intersectionFunctionTable atIndex:(NSUInteger)index { (void)intersectionFunctionTable; (void)index; }
- (void)setIntersectionFunctionTables:(const id<MTLIntersectionFunctionTable> __nullable *)intersectionFunctionTables withRange:(NSRange)range { (void)intersectionFunctionTables; (void)range; }
@end
