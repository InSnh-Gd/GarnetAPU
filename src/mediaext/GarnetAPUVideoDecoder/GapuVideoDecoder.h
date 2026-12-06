// SPDX-License-Identifier: MIT
#ifndef GARNETAPU_MEDIAEXT_VIDEO_DECODER_H
#define GARNETAPU_MEDIAEXT_VIDEO_DECODER_H

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <MediaExtension/MediaExtension.h>

NS_ASSUME_NONNULL_BEGIN

@interface GapuVideoDecoderExtension : NSObject <MEVideoDecoderExtension>
@end

@interface GapuVideoDecoder : NSObject <MEVideoDecoder>

- (nullable instancetype)initWithCodecType:(CMVideoCodecType)codecType
                    videoFormatDescription:(CMVideoFormatDescriptionRef)formatDescription
                        pixelBufferManager:(MEVideoDecoderPixelBufferManager *)pixelBufferManager
                                     error:(NSError * _Nullable * _Nullable)outError;

@end

NS_ASSUME_NONNULL_END

#endif // GARNETAPU_MEDIAEXT_VIDEO_DECODER_H
