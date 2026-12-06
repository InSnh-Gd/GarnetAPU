// SPDX-License-Identifier: MIT
#import "GapuVideoDecoder.h"
#import "GapuVcnClient.h"

#include "gapu_codec_parse.h"
#include "gapu_vcn_uapi.h"

#import <IOSurface/IOSurface.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <vector>

namespace {

constexpr FourCharCode kCodecTypeAV1 = 'av01';
constexpr FourCharCode kCodecTypeVP9 = 'vp09';
constexpr uint32_t     kDefaultFenceTimeoutMs = 1500u;

NSError *makeUnsupportedError(NSString *reason) {
    return [NSError errorWithDomain:MediaExtensionErrorDomain
                               code:MEErrorUnsupportedFeature
                           userInfo:@{ NSLocalizedDescriptionKey : reason ?: @"VCN hardware unavailable" }];
}

NSError *makeDecodeError(MEError code, NSString *reason) {
    return [NSError errorWithDomain:MediaExtensionErrorDomain
                               code:code
                           userInfo:@{ NSLocalizedDescriptionKey : reason ?: @"VCN decode error" }];
}

void extractAv1CFromFormatDesc(CMVideoFormatDescriptionRef fmt, gapu_av1_seq_hdr_t *outSeq) {
    if (!fmt || !outSeq) {
        return;
    }
    CFDictionaryRef atoms = static_cast<CFDictionaryRef>(
        CMFormatDescriptionGetExtension(fmt, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms));
    if (!atoms || CFGetTypeID(atoms) != CFDictionaryGetTypeID()) {
        return;
    }
    CFDataRef av1c = static_cast<CFDataRef>(CFDictionaryGetValue(atoms, CFSTR("av1C")));
    if (!av1c || CFGetTypeID(av1c) != CFDataGetTypeID()) {
        return;
    }
    const uint8_t *bytes = CFDataGetBytePtr(av1c);
    CFIndex len          = CFDataGetLength(av1c);
    if (bytes && len >= 4) {
        (void)gapu_av1_parse_av1c_config(bytes, static_cast<size_t>(len), outSeq);
    }
}

bool extractSampleBytes(CMSampleBufferRef sampleBuffer, std::vector<uint8_t> *outData) {
    if (!sampleBuffer || !outData) {
        return false;
    }
    CMBlockBufferRef blockBuf = CMSampleBufferGetDataBuffer(sampleBuffer);
    if (!blockBuf) {
        return false;
    }
    size_t totalLen = CMBlockBufferGetDataLength(blockBuf);
    if (totalLen == 0u || totalLen > GAPU_VCN_MAX_BITSTREAM_BYTES) {
        return false;
    }
    outData->resize(totalLen);
    OSStatus st = CMBlockBufferCopyDataBytes(blockBuf, 0u, totalLen, outData->data());
    return st == kCMBlockBufferNoErr;
}

} // namespace

/* ===================== MEVideoDecoderExtension ===================== */

@implementation GapuVideoDecoderExtension

- (nullable id<MEVideoDecoder>)videoDecoderWithCodecType:(CMVideoCodecType)codecType
                                  videoFormatDescription:(CMVideoFormatDescriptionRef)videoFormatDescription
                              videoDecoderSpecifications:(NSDictionary<NSString *, id> *)videoDecoderSpecifications
                                      pixelBufferManager:(MEVideoDecoderPixelBufferManager *)extensionPixelBufferManager
                                                   error:(NSError * _Nullable * _Nullable)error {
    (void)videoDecoderSpecifications;

    if (codecType != kCodecTypeAV1 && codecType != kCodecTypeVP9) {
        if (error) {
            *error = makeUnsupportedError(@"Unsupported codec type (only av01 and vp09 supported)");
        }
        return nil;
    }

    return [[GapuVideoDecoder alloc] initWithCodecType:codecType
                                videoFormatDescription:videoFormatDescription
                                    pixelBufferManager:extensionPixelBufferManager
                                                 error:error];
}

@end

/* ===================== MEVideoDecoder ===================== */

@implementation GapuVideoDecoder {
    std::unique_ptr<GapuMediaExt::VcnClient> _vcn;
    MEVideoDecoderPixelBufferManager        *_pixelBufferManager;
    gapu_vcn_codec_t                         _codec;
    gapu_vcn_pixfmt_t                        _pixfmt;
    uint32_t                                 _sessionId;
    uint32_t                                 _width;
    uint32_t                                 _height;
    uint32_t                                 _bitDepth;
    uint32_t                                 _frameCounter;
    uint32_t                                 _bsBufHandle;
    void                                    *_bsAlignedBuf;
    size_t                                   _bsAlignedCap;
    gapu_av1_seq_hdr_t                       _av1Seq;
    gapu_ref_frame_info_t                    _refs[GAPU_VCN_MAX_DPB_SLOTS];
    uint8_t                                  _nextDpbSlot;
    BOOL                                     _hwOperational;
}

- (nullable instancetype)initWithCodecType:(CMVideoCodecType)codecType
                    videoFormatDescription:(CMVideoFormatDescriptionRef)formatDescription
                        pixelBufferManager:(MEVideoDecoderPixelBufferManager *)pixelBufferManager
                                     error:(NSError * _Nullable * _Nullable)outError {
    self = [super init];
    if (!self) {
        return nil;
    }

    _pixelBufferManager = pixelBufferManager;
    _codec              = (codecType == kCodecTypeAV1) ? GAPU_VCN_CODEC_AV1 : GAPU_VCN_CODEC_VP9;
    _vcn                = std::make_unique<GapuMediaExt::VcnClient>();
    memset(&_av1Seq, 0, sizeof(_av1Seq));
    memset(_refs, 0, sizeof(_refs));

    gapu_vcn_caps_out_t caps {};
    if (!_vcn->openAndVerify(&caps)) {
        // Fail closed cleanly so macOS VideoToolbox falls back to software decode.
        if (outError) {
            *outError = makeUnsupportedError(
                @"AMDGarnetAPUVcnUserClient unavailable or VCN hardware ring not ready");
        }
        return nil;
    }

    const uint32_t needMask = (_codec == GAPU_VCN_CODEC_AV1)
                                  ? GAPU_VCN_CAP_CODEC_AV1
                                  : GAPU_VCN_CAP_CODEC_VP9;
    if ((caps.codec_mask & needMask) == 0u || (caps.flags & GAPU_VCN_CAP_FLAG_RING_READY) == 0u) {
        if (outError) {
            *outError = makeUnsupportedError(@"VCN hardware codec or ring capability not advertised");
        }
        return nil;
    }

    CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions(formatDescription);
    _width  = (dims.width > 0) ? static_cast<uint32_t>(dims.width) : 1920u;
    _height = (dims.height > 0) ? static_cast<uint32_t>(dims.height) : 1080u;
    if (_width < GAPU_VCN_MIN_WIDTH || _width > caps.max_width ||
        _height < GAPU_VCN_MIN_HEIGHT || _height > caps.max_height) {
        if (outError) {
            *outError = makeUnsupportedError(@"Video dimensions exceed VCN 3.1.x hardware limits");
        }
        return nil;
    }

    if (_codec == GAPU_VCN_CODEC_AV1) {
        extractAv1CFromFormatDesc(formatDescription, &_av1Seq);
    }

    _bitDepth = (_av1Seq.valid && _av1Seq.bit_depth == 10u) ? 10u : 8u;
    _pixfmt   = (_bitDepth > 8u) ? GAPU_VCN_PIXFMT_P010 : GAPU_VCN_PIXFMT_NV12;

    if (!_vcn->createSession(_codec, _width, _height, _bitDepth, _pixfmt, &_sessionId)) {
        if (outError) {
            *outError = makeUnsupportedError(@"Failed to create VCN hardware decode session");
        }
        return nil;
    }

    // Configure MEVideoDecoderPixelBufferManager with IOSurface-backed NV12/P010 output attributes.
    OSType cvFmt = (_pixfmt == GAPU_VCN_PIXFMT_P010)
                       ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
                       : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    _pixelBufferManager.pixelBufferAttributes = @{
        (NSString *)kCVPixelBufferPixelFormatTypeKey : @(cvFmt),
        (NSString *)kCVPixelBufferWidthKey           : @(_width),
        (NSString *)kCVPixelBufferHeightKey          : @(_height),
        (NSString *)kCVPixelBufferBytesPerRowAlignmentKey : @(GAPU_VCN_PITCH_ALIGN_BYTES),
        (NSString *)kCVPixelBufferIOSurfacePropertiesKey  : @{},
    };

    // Allocate reusable page-aligned bitstream upload staging buffer (4 MiB).
    _bsAlignedCap = 4u * 1024u * 1024u;
    if (posix_memalign(&_bsAlignedBuf, 4096u, _bsAlignedCap) != 0 || !_bsAlignedBuf) {
        _bsAlignedBuf = nullptr;
        _bsAlignedCap = 0u;
        if (outError) {
            *outError = makeUnsupportedError(@"Failed to allocate aligned bitstream staging buffer");
        }
        return nil;
    }

    if (!_vcn->registerSharedBuffer(_sessionId,
                                    GAPU_VCN_BUF_BITSTREAM,
                                    GAPU_VCN_DPB_SLOT_NONE,
                                    _bsAlignedBuf,
                                    _bsAlignedCap,
                                    0u,
                                    0u,
                                    0u,
                                    GAPU_VCN_BUF_FLAG_READ_ONLY,
                                    &_bsBufHandle)) {
        if (outError) {
            *outError = makeUnsupportedError(@"Failed to DMA-map bitstream buffer on VCN userclient");
        }
        return nil;
    }

    _hwOperational = YES;
    return self;
}

- (void)dealloc {
    if (_vcn && _vcn->isConnected() && _sessionId != 0u) {
        if (_bsBufHandle != 0u) {
            (void)_vcn->unregisterBuffer(_sessionId, _bsBufHandle);
            _bsBufHandle = 0u;
        }
        _vcn->destroySession(_sessionId);
        _sessionId = 0u;
    }
    if (_bsAlignedBuf) {
        free(_bsAlignedBuf);
        _bsAlignedBuf = nullptr;
    }
}

- (BOOL)isReadyForMoreMediaData {
    return _hwOperational;
}

- (BOOL)contentHasInterframeDependencies {
    return YES;
}

- (BOOL)canAcceptFormatDescription:(CMFormatDescriptionRef)formatDescription {
    if (!formatDescription || !_hwOperational) {
        return NO;
    }
    CMVideoCodecType ctype = CMFormatDescriptionGetMediaSubType(formatDescription);
    if ((_codec == GAPU_VCN_CODEC_AV1 && ctype != kCodecTypeAV1) ||
        (_codec == GAPU_VCN_CODEC_VP9 && ctype != kCodecTypeVP9)) {
        return NO;
    }
    CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions(formatDescription);
    return static_cast<uint32_t>(dims.width) == _width &&
           static_cast<uint32_t>(dims.height) == _height;
}

- (void)decodeFrameFromSampleBuffer:(CMSampleBufferRef)sampleBuffer
                            options:(MEDecodeFrameOptions *)options
                  completionHandler:(void (^)(CVImageBufferRef _Nullable imageBuffer,
                                              MEDecodeFrameStatus decodeStatus,
                                              NSError * _Nullable error))completionHandler {
    (void)options;

    if (!_hwOperational || !_vcn || !_vcn->isConnected()) {
        completionHandler(nil, 0, makeUnsupportedError(@"VCN hardware decoder unavailable"));
        return;
    }

    std::vector<uint8_t> packet;
    if (!extractSampleBytes(sampleBuffer, &packet)) {
        completionHandler(nil, 0, makeDecodeError(MEErrorParsingFailure, @"Empty or oversized sample buffer"));
        return;
    }

    if (packet.size() > _bsAlignedCap) {
        completionHandler(nil, 0, makeUnsupportedError(@"Frame bitstream exceeds staging capacity"));
        return;
    }

    gapu_vcn_submit_frame_in_t sub {};
    sub.session_id       = _sessionId;
    sub.codec            = static_cast<uint32_t>(_codec);
    sub.bitstream_handle = _bsBufHandle;
    sub.bitstream_offset = 0u;
    sub.bitstream_size   = static_cast<uint32_t>(packet.size());
    sub.frame_number     = ++_frameCounter;

    bool showFrame = true;
    uint8_t refreshFlags = 0u;
    uint8_t orderHint    = 0u;

    if (_codec == GAPU_VCN_CODEC_AV1) {
        auto av1Frame = std::make_unique<gapu_av1_frame_hdr_t>();
        gapu_codec_status_t st = gapu_av1_parse_packet(
            packet.data(), packet.size(), &_av1Seq, _refs, av1Frame.get());
        if (st != GAPU_CODEC_OK) {
            completionHandler(nil, 0, makeDecodeError(MEErrorParsingFailure, @"AV1 OBU syntax parse failed"));
            return;
        }
        sub.frame_width             = av1Frame->frame_width ? av1Frame->frame_width : _width;
        sub.frame_height            = av1Frame->frame_height ? av1Frame->frame_height : _height;
        sub.frame_type              = av1Frame->frame_type;
        sub.bit_depth               = _av1Seq.bit_depth ? _av1Seq.bit_depth : _bitDepth;
        sub.refresh_frame_flags     = av1Frame->refresh_frame_flags;
        sub.show_existing_frame_idx = av1Frame->frame_to_show_map_idx;
        sub.tile_cols               = av1Frame->tile_cols;
        sub.tile_rows               = av1Frame->tile_rows;
        sub.base_q_idx              = av1Frame->base_q_idx;
        if (av1Frame->show_frame)            sub.flags |= GAPU_VCN_FRAME_FLAG_SHOW_FRAME;
        if (av1Frame->show_existing_frame)   sub.flags |= GAPU_VCN_FRAME_FLAG_SHOW_EXISTING;
        if (av1Frame->film_grain.apply_grain) sub.flags |= GAPU_VCN_FRAME_FLAG_FILM_GRAIN;
        if (av1Frame->error_resilient_mode)  sub.flags |= GAPU_VCN_FRAME_FLAG_ERROR_RESILIENT;
        if (_av1Seq.valid)                   sub.flags |= GAPU_VCN_FRAME_FLAG_HAS_SEQ_HDR;
        memset(sub.ref_frame_slots, GAPU_VCN_DPB_SLOT_NONE, sizeof(sub.ref_frame_slots));
        for (unsigned i = 0u; i < GAPU_AV1_REFS_PER_FRAME; ++i) {
            sub.ref_frame_slots[i] = av1Frame->ref_frame_idx[i];
        }
        showFrame    = av1Frame->show_frame || av1Frame->show_existing_frame;
        refreshFlags = av1Frame->refresh_frame_flags;
        orderHint    = av1Frame->order_hint;
    } else {
        gapu_vp9_superframe_t sf {};
        if (gapu_vp9_parse_superframe(packet.data(), packet.size(), &sf) != GAPU_CODEC_OK ||
            sf.num_frames == 0u) {
            completionHandler(nil, 0, makeDecodeError(MEErrorParsingFailure, @"VP9 superframe parse failed"));
            return;
        }
        gapu_vp9_frame_hdr_t vp9Frame {};
        if (gapu_vp9_parse_frame_header(packet.data() + sf.frame_offsets[0],
                                        sf.frame_sizes[0], _refs, &vp9Frame) != GAPU_CODEC_OK) {
            completionHandler(nil, 0, makeDecodeError(MEErrorParsingFailure, @"VP9 header parse failed"));
            return;
        }
        sub.frame_width             = vp9Frame.width ? vp9Frame.width : _width;
        sub.frame_height            = vp9Frame.height ? vp9Frame.height : _height;
        sub.frame_type              = vp9Frame.keyframe ? 0u : (vp9Frame.intra_only ? 2u : 1u);
        sub.bit_depth               = vp9Frame.bit_depth ? vp9Frame.bit_depth : _bitDepth;
        sub.refresh_frame_flags     = vp9Frame.refresh_frame_flags;
        sub.show_existing_frame_idx = vp9Frame.frame_to_show_map_idx;
        sub.tile_cols               = 1u << vp9Frame.log2_tile_cols;
        sub.tile_rows               = 1u << vp9Frame.log2_tile_rows;
        sub.base_q_idx              = vp9Frame.base_q_idx;
        if (vp9Frame.show_frame)           sub.flags |= GAPU_VCN_FRAME_FLAG_SHOW_FRAME;
        if (vp9Frame.show_existing_frame)  sub.flags |= GAPU_VCN_FRAME_FLAG_SHOW_EXISTING;
        if (vp9Frame.error_resilient_mode) sub.flags |= GAPU_VCN_FRAME_FLAG_ERROR_RESILIENT;
        if (vp9Frame.intra_only)           sub.flags |= GAPU_VCN_FRAME_FLAG_INTRA_ONLY;
        memset(sub.ref_frame_slots, GAPU_VCN_DPB_SLOT_NONE, sizeof(sub.ref_frame_slots));
        for (unsigned i = 0u; i < GAPU_VP9_REFS_PER_FRAME; ++i) {
            sub.ref_frame_slots[i] = vp9Frame.ref_frame_idx[i];
        }
        showFrame    = vp9Frame.show_frame || vp9Frame.show_existing_frame;
        refreshFlags = vp9Frame.refresh_frame_flags;
    }

    memcpy(_bsAlignedBuf, packet.data(), packet.size());

    NSError *pbErr = nil;
    CVPixelBufferRef pixelBuffer = [_pixelBufferManager createPixelBufferAndReturnError:&pbErr];
    if (!pixelBuffer) {
        completionHandler(nil, 0, pbErr ?: makeDecodeError(MEErrorAllocationFailure, @"PixelBuffer allocation failed"));
        return;
    }

    IOSurfaceRef surface = CVPixelBufferGetIOSurface(pixelBuffer);
    if (!surface) {
        CVPixelBufferRelease(pixelBuffer);
        completionHandler(nil, 0, makeUnsupportedError(@"Output CVPixelBuffer lacks IOSurface backing"));
        return;
    }

    if (IOSurfaceLock(surface, 0, nullptr) != kIOReturnSuccess) {
        CVPixelBufferRelease(pixelBuffer);
        completionHandler(nil, 0, makeDecodeError(MEErrorInternalFailure, @"IOSurfaceLock failed"));
        return;
    }

    void    *surfBase    = IOSurfaceGetBaseAddress(surface);
    size_t   surfSize    = IOSurfaceGetAllocSize(surface);
    size_t   lumaStride  = IOSurfaceGetBytesPerRowOfPlane(surface, 0);
    void    *chromaBase  = IOSurfaceGetBaseAddressOfPlane(surface, 1);
    uint32_t surfId      = IOSurfaceGetID(surface);
    uint32_t chromaOff   = 0u;
    if (chromaBase && surfBase &&
        reinterpret_cast<uintptr_t>(chromaBase) > reinterpret_cast<uintptr_t>(surfBase)) {
        chromaOff = static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(chromaBase) - reinterpret_cast<uintptr_t>(surfBase));
    }

    uint32_t outHandle = 0u;
    uint8_t  dpbSlot   = _nextDpbSlot;
    _nextDpbSlot       = static_cast<uint8_t>((_nextDpbSlot + 1u) % GAPU_VCN_MAX_DPB_SLOTS);

    if (!_vcn->registerSharedBuffer(_sessionId,
                                    GAPU_VCN_BUF_OUTPUT,
                                    dpbSlot,
                                    surfBase,
                                    surfSize,
                                    static_cast<uint32_t>(lumaStride),
                                    chromaOff,
                                    surfId,
                                    GAPU_VCN_BUF_FLAG_IOSURFACE,
                                    &outHandle)) {
        IOSurfaceUnlock(surface, 0, nullptr);
        CVPixelBufferRelease(pixelBuffer);
        _hwOperational = NO;
        completionHandler(nil, 0, makeUnsupportedError(@"Failed to DMA-map output IOSurface"));
        return;
    }

    sub.output_handle        = outHandle;
    sub.target_dpb_slot      = dpbSlot;
    sub.output_stride        = static_cast<uint32_t>(lumaStride);
    sub.output_chroma_offset = chromaOff;

    gapu_vcn_submit_frame_out_t subOut {};
    bool submitted = _vcn->submitDecodeFrame(&sub, &subOut);
    bool completed = false;
    if (submitted) {
        submitted = _vcn->waitFence(_sessionId, subOut.fence_value, kDefaultFenceTimeoutMs, &completed);
    }

    (void)_vcn->unregisterBuffer(_sessionId, outHandle);
    IOSurfaceUnlock(surface, 0, nullptr);

    if (!submitted || !completed) {
        CVPixelBufferRelease(pixelBuffer);
        _hwOperational = NO;
        // Fail closed with MEErrorUnsupportedFeature so VideoToolbox falls back cleanly to SW decode.
        completionHandler(nil, 0, makeUnsupportedError(
            @"VCN hardware decode ring submission unavailable or timed out"));
        return;
    }

    for (uint8_t r = 0u; r < GAPU_VCN_MAX_DPB_SLOTS; ++r) {
        if ((refreshFlags & (1u << r)) != 0u) {
            _refs[r].valid      = true;
            _refs[r].width      = sub.frame_width;
            _refs[r].height     = sub.frame_height;
            _refs[r].order_hint = orderHint;
        }
    }

    if (!showFrame) {
        CVPixelBufferRelease(pixelBuffer);
        completionHandler(nil, MEDecodeFrameNoStatus, nil);
        return;
    }

    completionHandler(pixelBuffer, MEDecodeFrameNoStatus, nil);
    CVPixelBufferRelease(pixelBuffer);
}

@end
