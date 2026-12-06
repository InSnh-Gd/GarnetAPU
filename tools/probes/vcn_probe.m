/* SPDX-License-Identifier: MIT
 * VideoToolbox H.264 / HEVC hardware VCN decode & encode probe for GarnetAPU.
 * Usage: vcn_probe [--hevc] [--frames <N>]
 */
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int encodedCount;
    int decodedCount;
    VTDecompressionSessionRef decomp;
} ProbeCtx;

static void onDecompressed(void *refCon,
                           void *sourceFrameRefCon,
                           OSStatus status,
                           VTDecodeInfoFlags infoFlags,
                           CVImageBufferRef imageBuffer,
                           CMTime pts,
                           CMTime dur) {
    (void)sourceFrameRefCon;
    (void)infoFlags;
    (void)pts;
    (void)dur;
    ProbeCtx *ctx = (ProbeCtx *)refCon;
    if (status == noErr && imageBuffer != NULL) {
        ctx->decodedCount++;
    }
}

static void onCompressed(void *refCon,
                         void *sourceFrameRefCon,
                         OSStatus status,
                         VTEncodeInfoFlags infoFlags,
                         CMSampleBufferRef sampleBuffer) {
    (void)sourceFrameRefCon;
    (void)infoFlags;
    ProbeCtx *ctx = (ProbeCtx *)refCon;
    if (status != noErr || !sampleBuffer) {
        return;
    }
    ctx->encodedCount++;

    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sampleBuffer);
    if (!ctx->decomp && fmt) {
        VTDecompressionOutputCallbackRecord cb = { onDecompressed, ctx };
        CFDictionaryRef decSpec = (__bridge CFDictionaryRef)@{
            (__bridge NSString *)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: @YES
        };
        VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, decSpec, NULL, &cb, &ctx->decomp);
    }
    if (ctx->decomp) {
        VTDecodeInfoFlags outFlags = 0;
        VTDecompressionSessionDecodeFrame(ctx->decomp, sampleBuffer, 0, NULL, &outFlags);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        CMVideoCodecType codec = kCMVideoCodecType_H264;
        const char *codecName = "H.264";
        int numFrames = 8;

        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--hevc") == 0) {
                codec = kCMVideoCodecType_HEVC;
                codecName = "HEVC";
            } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
                numFrames = atoi(argv[++i]);
                if (numFrames < 1) numFrames = 1;
            }
        }

        Boolean hwH264 = VTIsHardwareDecodeSupported(kCMVideoCodecType_H264);
        Boolean hwHEVC = VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC);
        printf("VT_HW_DECODE: H264=%d HEVC=%d\n", hwH264 ? 1 : 0, hwHEVC ? 1 : 0);

        ProbeCtx ctx;
        memset(&ctx, 0, sizeof(ctx));

        CFDictionaryRef encSpec = (__bridge CFDictionaryRef)@{
            (__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @YES
        };
        VTCompressionSessionRef comp = NULL;
        OSStatus st = VTCompressionSessionCreate(
            kCFAllocatorDefault, 1280, 720, codec, encSpec, NULL, NULL,
            onCompressed, &ctx, &comp);
        if (st != noErr || !comp) {
            fprintf(stderr, "FAIL: VTCompressionSessionCreate(%s) status=%d\n", codecName, (int)st);
            return 1;
        }

        CFBooleanRef usingHW = kCFBooleanFalse;
        VTSessionCopyProperty(comp, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
                              kCFAllocatorDefault, &usingHW);
        printf("VT_ENCODER(%s): usingHW=%d\n", codecName,
               (usingHW && CFBooleanGetValue(usingHW)) ? 1 : 0);
        if (usingHW) {
            CFRelease(usingHW);
        }

        VTSessionSetProperty(comp, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
        VTCompressionSessionPrepareToEncodeFrames(comp);

        for (int i = 0; i < numFrames; ++i) {
            CVPixelBufferRef pb = NULL;
            st = CVPixelBufferCreate(kCFAllocatorDefault, 1280, 720,
                                     kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                     NULL, &pb);
            if (st != noErr || !pb) {
                fprintf(stderr, "FAIL: CVPixelBufferCreate status=%d\n", (int)st);
                return 1;
            }
            CVPixelBufferLockBaseAddress(pb, 0);
            uint8_t *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
            size_t ySize = CVPixelBufferGetBytesPerRowOfPlane(pb, 0) * CVPixelBufferGetHeightOfPlane(pb, 0);
            memset(y, (uint8_t)(32 + i * 16), ySize);
            CVPixelBufferUnlockBaseAddress(pb, 0);

            CMTime pts = CMTimeMake(i, 30);
            VTCompressionSessionEncodeFrame(comp, pb, pts, kCMTimeInvalid, NULL, NULL, NULL);
            CVPixelBufferRelease(pb);
        }

        VTCompressionSessionCompleteFrames(comp, kCMTimeInvalid);
        if (ctx.decomp) {
            VTDecompressionSessionWaitForAsynchronousFrames(ctx.decomp);
            VTDecompressionSessionInvalidate(ctx.decomp);
            CFRelease(ctx.decomp);
        }
        VTCompressionSessionInvalidate(comp);
        CFRelease(comp);

        printf("VCN_ROUNDTRIP(%s): encoded=%d decoded=%d\n",
               codecName, ctx.encodedCount, ctx.decodedCount);
        if (ctx.encodedCount < numFrames || ctx.decodedCount < numFrames) {
            fprintf(stderr, "FAIL: incomplete VideoToolbox round-trip\n");
            return 1;
        }
        printf("PASS: VideoToolbox %s round-trip verified\n", codecName);
        return 0;
    }
}
