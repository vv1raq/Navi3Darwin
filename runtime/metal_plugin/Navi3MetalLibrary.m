#import "Navi3MetalLibrary.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalFFI.h"

@implementation Navi3MetalFunction {
    NSString *_name;
    MTLFunctionType _type;
}
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) {
        _handle = handle; _navi3Device = device;
        const char *n = navi3_function_name(handle);
        _name = n ? [NSString stringWithUTF8String:n] : @"";
        uint32_t st = navi3_function_stage(handle);
        _type = (st==0)?MTLFunctionTypeVertex:((st==1)?MTLFunctionTypeFragment:MTLFunctionTypeKernel);
    }
    return self;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)name { return _name; }
- (MTLFunctionType)functionType { return _type; }
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSInteger)patchControlPointCount { return -1; }
- (NSArray<MTLVertexAttribute *> *)vertexAttributes { return @[]; }
- (NSArray<MTLAttribute *> *)stageInputAttributes { return @[]; }
- (NSDictionary<NSString *,MTLFunctionConstant *> *)functionConstantsDictionary { return @{}; }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)bufferIndex { (void)bufferIndex; return nil; }
- (id<MTLArgumentEncoder>)newArgumentEncoderWithBufferIndex:(NSUInteger)bufferIndex reflection:(MTLAutoreleasedArgument *)reflection { (void)bufferIndex; (void)reflection; return nil; }
- (MTLFunctionOptions)options { return 0; }
- (NSString *)label { return _name; }
- (void)setLabel:(NSString *)label { (void)label; }
@end

@implementation Navi3MetalLibrary
- (instancetype)initWithHandle:(void *)handle device:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _handle = handle; _navi3Device = device; }
    return self;
}
- (void)dealloc { if (_handle) { navi3_library_destroy(_handle); _handle=NULL; } }
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (NSSet<NSString *> *)functionNames {
    NSMutableSet *s = [NSMutableSet set];
    uint32_t n = navi3_library_function_count(_handle);
    for (uint32_t i=0;i<n;i++) {
        void *f = navi3_library_function_at(_handle, i);
        if (!f) continue;
        const char *nm = navi3_function_name(f);
        if (nm) [s addObject:[NSString stringWithUTF8String:nm]];
    }
    return s;
}
- (MTLLibraryType)type { return MTLLibraryTypeExecutable; }
- (NSString *)installName { return nil; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)functionName {
    if (!_handle || !functionName) return nil;
    void *f = navi3_library_function_named(_handle, functionName.UTF8String);
    if (!f) return nil;
    return [[Navi3MetalFunction alloc] initWithHandle:f device:_navi3Device];
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)constantValues error:(__autoreleasing NSError **)error {
    (void)constantValues;
    id<MTLFunction> f = [self newFunctionWithName:name];
    if (!f && error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Function not found or specialization unsupported"}];
    return f;
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)constantValues completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    NSError *err=nil; id<MTLFunction> f=[self newFunctionWithName:name constantValues:constantValues error:&err];
    if (completionHandler) completionHandler(f, err);
}
- (void)newFunctionWithDescriptor:(MTLFunctionDescriptor *)descriptor completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    NSError *err=nil; id<MTLFunction> f=[self newFunctionWithDescriptor:descriptor error:&err];
    if (completionHandler) completionHandler(f, err);
}
- (id<MTLFunction>)newFunctionWithDescriptor:(MTLFunctionDescriptor *)descriptor error:(__autoreleasing NSError **)error {
    return [self newFunctionWithName:descriptor.name constantValues:nil error:error];
}
- (void)newIntersectionFunctionWithDescriptor:(MTLIntersectionFunctionDescriptor *)descriptor completionHandler:(void (^)(id<MTLFunction> _Nullable, NSError * _Nullable))completionHandler {
    NSError *err=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Intersection functions not supported"}];
    (void)descriptor; if (completionHandler) completionHandler(nil, err);
}
- (id<MTLFunction>)newIntersectionFunctionWithDescriptor:(MTLIntersectionFunctionDescriptor *)descriptor error:(__autoreleasing NSError **)error {
    (void)descriptor; if (error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Intersection functions not supported"}]; return nil;
}
@end
