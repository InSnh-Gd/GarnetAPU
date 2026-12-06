// SPDX-License-Identifier: MIT
// Minimal host application bundling GarnetAPUVideoDecoder.appex so macOS
// LaunchServices / PlugInKit discovers and registers the AV1/VP9 MediaExtension.

#import <Foundation/Foundation.h>

int main(int argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSBundle *bundle = [NSBundle mainBundle];
        NSString *plugInsPath = [bundle builtInPlugInsPath];
        NSString *appexPath = [plugInsPath stringByAppendingPathComponent:@"GarnetAPUVideoDecoder.appex"];
        BOOL exists = [[NSFileManager defaultManager] fileExistsAtPath:appexPath];

        NSLog(@"GarnetAPUApp: host bundle=%@ appex=%@ present=%@",
              bundle.bundleIdentifier, appexPath, exists ? @"YES" : @"NO");
        return exists ? 0 : 1;
    }
}
