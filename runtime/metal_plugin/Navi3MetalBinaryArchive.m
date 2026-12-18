#import "Navi3MetalBinaryArchive.h"
#import "Navi3MetalDevice.h"
#import "Navi3MetalPipeline.h"
#import "Navi3MetalLibrary.h"

@implementation Navi3MetalBinaryArchive {
    NSMutableDictionary<NSString*, NSData*> *_functions; // name -> serialized payload
}
- (instancetype)initWithDevice:(Navi3MetalDevice *)device {
    if ((self=[super init])) { _navi3Device = device; _functions = [NSMutableDictionary dictionary]; }
    return self;
}
- (id<MTLDevice>)device { return (id)_navi3Device; }
- (NSString *)label { return nil; }
- (void)setLabel:(NSString *)label { (void)label; }
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor *)descriptor error:(NSError **)error {
    if (!descriptor.computeFunction) {
        if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Missing compute function"}];
        return NO;
    }
    NSString *name = descriptor.computeFunction.name ?: @"kernel";
    // Store a marker payload; real serialization is handled by Rust library blob.
    _functions[name] = [name dataUsingEncoding:NSUTF8StringEncoding];
    return YES;
}
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor error:(NSError **)error {
    if (!descriptor.vertexFunction) {
        if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Missing vertex function"}];
        return NO;
    }
    NSString *name = descriptor.vertexFunction.name ?: @"vertex";
    _functions[name] = [name dataUsingEncoding:NSUTF8StringEncoding];
    if (descriptor.fragmentFunction.name)
        _functions[descriptor.fragmentFunction.name] = [descriptor.fragmentFunction.name dataUsingEncoding:NSUTF8StringEncoding];
    return YES;
}
- (BOOL)addTileRenderPipelineFunctionsWithDescriptor:(MTLTileRenderPipelineDescriptor *)descriptor error:(NSError **)error {
    (void)descriptor;
    if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Tile render pipelines not supported"}];
    return NO;
}
- (BOOL)addMeshRenderPipelineFunctionsWithDescriptor:(MTLMeshRenderPipelineDescriptor *)descriptor error:(NSError **)error {
    (void)descriptor;
    if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Mesh render pipelines not supported"}];
    return NO;
}
- (BOOL)addFunctionWithDescriptor:(MTLFunctionDescriptor *)descriptor library:(id<MTLLibrary>)library error:(NSError **)error {
    (void)library;
    if (!descriptor.name) { if(error) *error=[NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Missing function name"}]; return NO; }
    _functions[descriptor.name] = [descriptor.name dataUsingEncoding:NSUTF8StringEncoding];
    return YES;
}
- (BOOL)addLibraryWithDescriptor:(MTLStitchedLibraryDescriptor *)descriptor error:(NSError **)error {
    (void)descriptor;
    if (error) *error = [NSError errorWithDomain:@"Navi3Metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:@"Stitched libraries are not supported by this backend"}];
    return NO;
}
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {
    NSDictionary *payload = @{ @"format": @"Navi3BinaryArchive", @"version": @1, @"functions": _functions.allKeys ?: @[] };
    NSData *data = [NSPropertyListSerialization dataWithPropertyList:payload format:NSPropertyListBinaryFormat_v1_0 options:0 error:error];
    if (!data) return NO;
    return [data writeToURL:url options:NSDataWritingAtomic error:error];
}
- (NSData *)serializeDataAndReturnError:(NSError **)error {
    NSDictionary *payload = @{ @"format": @"Navi3BinaryArchive", @"version": @1, @"functions": _functions.allKeys ?: @[] };
    return [NSPropertyListSerialization dataWithPropertyList:payload format:NSPropertyListBinaryFormat_v1_0 options:0 error:error];
}
@end
