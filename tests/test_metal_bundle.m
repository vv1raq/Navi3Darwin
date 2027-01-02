#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

// Load the packaged plugin in a separate process, without opening a PCI device.
int main(int argc, const char* argv[]) {
    @autoreleasepool {
        if (argc != 2) return 2;
        NSBundle* bundle = [NSBundle bundleWithPath:[NSString stringWithUTF8String:argv[1]]];
        NSError* error = nil;
        if (![bundle loadAndReturnError:&error]) {
            NSLog(@"Metal plugin load failed %@", error);
            return 1;
        }
        Class device = bundle.principalClass;
        if (![NSStringFromClass(device) isEqualToString:@"Navi3MetalDevice"]) return 1;
        for (NSString* name in @[@"initWithDextHandle:", @"newCommandQueue",
                                 @"newBufferWithLength:options:", @"newTextureWithDescriptor:",
                                 @"newLibraryWithSource:options:error:",
                                 @"newComputePipelineStateWithFunction:error:",
                                 @"newRenderPipelineStateWithDescriptor:error:"]) {
            if (![device instancesRespondToSelector:NSSelectorFromString(name)]) {
                NSLog(@"Missing Metal device method %@", name);
                return 1;
            }
        }
        NSLog(@"Metal plugin loaded, device methods present");
    }
    return 0;
}
