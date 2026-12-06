/* SPDX-License-Identifier: MIT
 * Metal 3 identity, bit-exact compute readback, and multi-GB Shared-RAM stress probe.
 * Usage: mtl_probe [--device <substring>] [--shared-ram-mb <MB>]
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static NSString *const kComputeSrc =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "kernel void gapu_check(device const uint *inBuf [[buffer(0)]],\n"
     "                       device uint *outBuf [[buffer(1)]],\n"
     "                       uint id [[thread_position_in_grid]]) {\n"
     "    outBuf[id] = inBuf[id] * 3u + 7u;\n"
     "}\n"
     "kernel void gapu_fill(device uint *buf [[buffer(0)]],\n"
     "                      constant uint &seed [[buffer(1)]],\n"
     "                      uint id [[thread_position_in_grid]]) {\n"
     "    buf[id] = (id ^ seed) * 2654435761u;\n"
     "}\n";

static int runComputeTest(id<MTLDevice> dev, uint32_t sharedRamMB) {
    NSError *err = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:kComputeSrc options:nil error:&err];
    if (!lib) {
        fprintf(stderr, "FAIL: compile Metal library: %s\n",
                err ? err.localizedDescription.UTF8String : "unknown");
        return 1;
    }

    id<MTLFunction> checkFn = [lib newFunctionWithName:@"gapu_check"];
    id<MTLFunction> fillFn  = [lib newFunctionWithName:@"gapu_fill"];
    id<MTLComputePipelineState> checkPso = [dev newComputePipelineStateWithFunction:checkFn error:&err];
    id<MTLComputePipelineState> fillPso  = [dev newComputePipelineStateWithFunction:fillFn error:&err];
    if (!checkPso || !fillPso) {
        fprintf(stderr, "FAIL: pipeline creation: %s\n",
                err ? err.localizedDescription.UTF8String : "unknown");
        return 1;
    }

    id<MTLCommandQueue> queue = [dev newCommandQueue];
    if (!queue) {
        fprintf(stderr, "FAIL: newCommandQueue returned nil\n");
        return 1;
    }

    /* 1) Bit-exact compute readback (65536 uint32 elements). */
    const uint32_t count = 65536u;
    const size_t bytes   = (size_t)count * sizeof(uint32_t);
    id<MTLBuffer> inBuf  = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> outBuf = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    uint32_t *inPtr = (uint32_t *)inBuf.contents;
    for (uint32_t i = 0; i < count; ++i) {
        inPtr[i] = i ^ 0x5A5A1234u;
    }

    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    [enc setComputePipelineState:checkPso];
    [enc setBuffer:inBuf offset:0 atIndex:0];
    [enc setBuffer:outBuf offset:0 atIndex:1];
    MTLSize grid = MTLSizeMake(count, 1, 1);
    MTLSize tg   = MTLSizeMake(MIN((NSUInteger)256, checkPso.maxTotalThreadsPerThreadgroup), 1, 1);
    [enc dispatchThreads:grid threadsPerThreadgroup:tg];
    [enc endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) {
        fprintf(stderr, "FAIL: compute command buffer status=%ld\n", (long)cb.status);
        return 1;
    }

    const uint32_t *outPtr = (const uint32_t *)outBuf.contents;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t want = inPtr[i] * 3u + 7u;
        if (outPtr[i] != want) {
            fprintf(stderr, "FAIL: mismatch at [%u]: got=0x%08x want=0x%08x\n",
                    i, outPtr[i], want);
            return 1;
        }
    }
    printf("PASS: bit-exact Metal compute readback (%u u32 elements)\n", count);

    /* 2) Optional multi-GB Mechanism B Shared-RAM stress beyond 512 MiB BIOS UMA. */
    if (sharedRamMB > 0) {
        const uint32_t chunkMB = 64u;
        const size_t chunkBytes = (size_t)chunkMB * 1024u * 1024u;
        const uint32_t chunkElems = (uint32_t)(chunkBytes / sizeof(uint32_t));
        const uint32_t numChunks = (sharedRamMB + chunkMB - 1u) / chunkMB;

        NSMutableArray<id<MTLBuffer>> *chunks = [NSMutableArray arrayWithCapacity:numChunks];
        id<MTLBuffer> readback = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];

        for (uint32_t c = 0; c < numChunks; ++c) {
            id<MTLBuffer> priv = [dev newBufferWithLength:chunkBytes
                                                  options:MTLResourceStorageModePrivate];
            if (!priv) {
                fprintf(stderr, "FAIL: OOM allocating private chunk %u/%u (%u MB total)\n",
                        c + 1u, numChunks, (c + 1u) * chunkMB);
                return 1;
            }
            [chunks addObject:priv];

            uint32_t seed = 0xA1000000u + c;
            id<MTLCommandBuffer> fcb = [queue commandBuffer];
            id<MTLComputeCommandEncoder> fenc = [fcb computeCommandEncoder];
            [fenc setComputePipelineState:fillPso];
            [fenc setBuffer:priv offset:0 atIndex:0];
            [fenc setBytes:&seed length:sizeof(seed) atIndex:1];
            [fenc dispatchThreads:MTLSizeMake(chunkElems, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [fenc endEncoding];

            id<MTLBlitCommandEncoder> blit = [fcb blitCommandEncoder];
            [blit copyFromBuffer:priv sourceOffset:(chunkBytes - 4096)
                        toBuffer:readback destinationOffset:0 size:4096];
            [blit endEncoding];
            [fcb commit];
            [fcb waitUntilCompleted];
            if (fcb.status != MTLCommandBufferStatusCompleted) {
                fprintf(stderr, "FAIL: stress chunk %u failed (status=%ld)\n",
                        c, (long)fcb.status);
                return 1;
            }

            const uint32_t *tail = (const uint32_t *)readback.contents;
            const uint32_t baseIdx = chunkElems - 1024u;
            for (uint32_t j = 0; j < 1024u; ++j) {
                uint32_t want = ((baseIdx + j) ^ seed) * 2654435761u;
                if (tail[j] != want) {
                    fprintf(stderr, "FAIL: Shared-RAM chunk %u tail[%u] mismatch\n", c, j);
                    return 1;
                }
            }
        }
        printf("PASS: Shared-RAM private-pool stress verified (%u MB across %u chunks)\n",
               numChunks * chunkMB, numChunks);
    }

    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *filter = NULL;
        uint32_t sharedRamMB = 0;

        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) {
                filter = argv[++i];
            } else if (strcmp(argv[i], "--shared-ram-mb") == 0 && i + 1 < argc) {
                sharedRamMB = (uint32_t)strtoul(argv[++i], NULL, 10);
            }
        }

        NSArray<id<MTLDevice>> *devices = MTLCopyAllDevices();
        if (devices.count == 0) {
            fprintf(stderr, "FAIL: no Metal devices found\n");
            return 1;
        }

        int tested = 0;
        for (id<MTLDevice> dev in devices) {
            const char *name = dev.name.UTF8String;
            printf("DEVICE: name=\"%s\" regID=0x%llx lowPower=%d headless=%d removable=%d "
                   "unified=%d loc=%lu maxWorkingSet=%lluMB\n",
                   name,
                   (unsigned long long)dev.registryID,
                   dev.isLowPower ? 1 : 0,
                   dev.isHeadless ? 1 : 0,
                   dev.isRemovable ? 1 : 0,
                   dev.hasUnifiedMemory ? 1 : 0,
                   (unsigned long)dev.location,
                   (unsigned long long)(dev.recommendedMaxWorkingSetSize >> 20));

            if (filter && strstr(name, filter) == NULL) {
                continue;
            }
            if (!filter && strstr(name, "AMD") == NULL && strstr(name, "Radeon") == NULL) {
                continue;
            }
            if (runComputeTest(dev, sharedRamMB) != 0) {
                return 1;
            }
            tested++;
        }

        if (tested == 0) {
            fprintf(stderr, "FAIL: no matching Metal device tested (filter=%s)\n",
                    filter ? filter : "AMD/Radeon");
            return 1;
        }
        return 0;
    }
}
