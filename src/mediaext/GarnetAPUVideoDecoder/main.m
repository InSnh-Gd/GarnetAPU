// SPDX-License-Identifier: MIT
// MediaExtension XPC service entrypoint for GarnetAPUVideoDecoder.appex.

#import <ExtensionFoundation/ExtensionFoundation.h>
#import <MediaExtension/MediaExtension.h>

int main(int argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    MEExtensionMain();
    return 0;
}
