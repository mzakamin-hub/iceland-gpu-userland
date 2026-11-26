// Ours (MIT). See iceland-camera-stream.h. The pump runs on one serial queue; the CMIOExtension asks for start and stop on
// its client queue, so those two hand the work to the pump queue and wait for it. Two producers:
//
//   kernel   IOKit user client of the in-kernel IcelandCamera service: wait, convert (raw10.c), send;
//   pattern  a dispatch timer at 30 Hz that fills a colour-bar picture (iceland-camera-pattern.c) and sends it.
//
// Every picture leaves as a CVPixelBuffer from a pool (IOSurface-backed, as CMIO wants for a stream), described by a
// CMVideoFormatDescription made from that buffer, and wrapped in a CMSampleBuffer whose presentation time is the host
// clock's now and whose duration is 1/30 s.
//
// kit2-cam: three formats when the service publishes IcelandCameraFormats != 0 (the kernel word icecam_fmt, default 1;
// a kernel without the property counts as 1): index 0 the 816 x 612 32BGRA of w4..kit2 (so a client that asked for index
// 0 before gets the same), 1 the same size as 420v, 2 1280 x 720 420v (the centre 16:9 of the frame; FaceTime's size).
// 420v buffers carry BT.709 (matrix, primaries, transfer), as their format descriptions do. Every pool asks 64-byte rows
// (AdrenoMetal #74: the GPU imports IOSurfaces whose rows are aligned to 16; 64 covers it). White balance: grey world
// (raw10.c) unless the service publishes IcelandCameraAWB = 0 (icecam_awb=0).
#import "iceland-camera-stream.h"

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>

#import "iceland-camera-kernel.h"
#import "iceland-camera-log.h"
#import "iceland-camera-pattern.h"
#include "raw10.h"

static const int32_t kIcelandCameraFrameRate = 30;
static const uint64_t kIcelandCameraWaitTimeoutMS = 500;
static const uint64_t kIcelandCameraLogEvery = 150;      // a line every five seconds of pictures

typedef struct {
    OSType pixelFormat;
    int32_t width;
    int32_t height;
} IcelandCameraMode;

enum { kIcelandCameraModeCount = 3 };

static const IcelandCameraMode kIcelandCameraModes[kIcelandCameraModeCount] = {
    {kCVPixelFormatType_32BGRA, ICELAND_RAW10_OUTPUT_WIDTH, ICELAND_RAW10_OUTPUT_HEIGHT},
    {kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, ICELAND_RAW10_OUTPUT_WIDTH, ICELAND_RAW10_OUTPUT_HEIGHT},
    {kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 1280, 720},
};

static NSError *iceland_camera_stream_error(NSInteger code, NSString *description)
{
    return [NSError errorWithDomain:@"org.iceland.camera" code:code
                           userInfo:@{NSLocalizedDescriptionKey : description}];
}

static BOOL iceland_camera_mode_is_yuv(const IcelandCameraMode *mode)
{
    return mode->pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

@interface IcelandCameraStreamSource () {
    dispatch_queue_t _queue;
    CMVideoFormatDescriptionRef _formatDescriptions[kIcelandCameraModeCount];
    NSArray<CMIOExtensionStreamFormat *> *_streamFormats;
    CVPixelBufferPoolRef _pools[kIcelandCameraModeCount];
    NSUInteger _modeCount;
    NSUInteger _activeIndex;
    iceland_raw10_wb _whiteBalance;
    uint8_t *_scratch;
    iceland_camera_kernel _kernel;
    dispatch_source_t _timer;
    uint64_t _served;
    uint64_t _torn;
    uint32_t _patternFrame;
    NSString *_failureReason;
    BOOL _kernelOpen;
    BOOL _streaming;
    BOOL _patternMode;
    BOOL _reportedFailure;
}

- (BOOL)startOnQueue;
- (void)stopOnQueue;
- (void)pumpKernel;
- (void)pumpPattern;
- (CVPixelBufferPoolRef)poolForActiveMode;
- (void)sendPixelBuffer:(CVPixelBufferRef)pixelBuffer sequence:(uint64_t)sequence;
- (void)noteFailure:(NSString *)reason;

@end

@implementation IcelandCameraStreamSource

- (instancetype)initWithPatternMode:(BOOL)patternMode
{
    self = [super init];
    if (self) {
        CMTime duration = CMTimeMake(1, kIcelandCameraFrameRate);
        NSMutableArray<CMIOExtensionStreamFormat *> *formats = [NSMutableArray array];
        NSDictionary *bt709 = @{
            (id)kCVImageBufferYCbCrMatrixKey : (id)kCVImageBufferYCbCrMatrix_ITU_R_709_2,
            (id)kCVImageBufferColorPrimariesKey : (id)kCVImageBufferColorPrimaries_ITU_R_709_2,
            (id)kCVImageBufferTransferFunctionKey : (id)kCVImageBufferTransferFunction_ITU_R_709_2,
        };

        _queue = dispatch_queue_create("org.iceland.camera.frames", DISPATCH_QUEUE_SERIAL);
        _patternMode = patternMode;
        _modeCount = iceland_camera_kernel_property("IcelandCameraFormats", 1) != 0 ? kIcelandCameraModeCount : 1;
        _activeIndex = 0;
        iceland_raw10_wb_init(&_whiteBalance, iceland_camera_kernel_property("IcelandCameraAWB", 1) != 0);

        // The formats and their descriptions; validFrameDurations nil: the one duration, given as both the longest and
        // the shortest.
        for (NSUInteger i = 0; i < _modeCount; i++) {
            const IcelandCameraMode *mode = &kIcelandCameraModes[i];
            OSStatus status = CMVideoFormatDescriptionCreate(
                kCFAllocatorDefault, (CMVideoCodecType)mode->pixelFormat, mode->width, mode->height,
                iceland_camera_mode_is_yuv(mode) ? (__bridge CFDictionaryRef)bt709 : NULL, &_formatDescriptions[i]);
            if (status != noErr || !_formatDescriptions[i]) {
                iceland_camera_log("start: no format description for format %lu (%d)", (unsigned long)i, (int)status);
                return nil;
            }
            CMIOExtensionStreamFormat *format =
                [CMIOExtensionStreamFormat streamFormatWithFormatDescription:_formatDescriptions[i]
                                                            maxFrameDuration:duration
                                                            minFrameDuration:duration
                                                          validFrameDurations:nil];
            if (!format)
                return nil;
            [formats addObject:format];
        }
        _streamFormats = [formats copy];
        iceland_camera_log("start: %lu format(s), white balance %s", (unsigned long)_modeCount,
                           _whiteBalance.enabled ? "grey world" : "fixed");
    }
    return self;
}

- (void)dealloc
{
    if (_timer)
        dispatch_source_cancel(_timer);
    if (_kernelOpen) {
        iceland_camera_kernel_stop(&_kernel);
        iceland_camera_kernel_unmap(&_kernel);
        iceland_camera_kernel_close(&_kernel);
    }
    for (NSUInteger i = 0; i < kIcelandCameraModeCount; i++) {
        if (_pools[i])
            CVPixelBufferPoolRelease(_pools[i]);
        if (_formatDescriptions[i])
            CFRelease(_formatDescriptions[i]);
    }
    free(_scratch);
}

#pragma mark - CMIOExtensionStreamSource

- (NSArray<CMIOExtensionStreamFormat *> *)formats
{
    return _streamFormats;
}

- (NSSet<CMIOExtensionProperty> *)availableProperties
{
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex, CMIOExtensionPropertyStreamFrameDuration, nil];
}

- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)properties
                                                            error:(NSError **)outError
{
    // The dictionary form wants CMIOExtensionPropertyState values; the typed accessors make those themselves (the
    // index an NSNumber, the duration a CMTime as its dictionary).
    CMIOExtensionStreamProperties *answer = [CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];

    (void)outError;
    // (one word, written only by setStreamProperties on the pump queue: read here without waiting for that queue)
    if ([properties containsObject:CMIOExtensionPropertyStreamActiveFormatIndex])
        answer.activeFormatIndex = @(_activeIndex);
    if ([properties containsObject:CMIOExtensionPropertyStreamFrameDuration]) {
        answer.frameDuration =
            CFBridgingRelease(CMTimeCopyAsDictionary(CMTimeMake(1, kIcelandCameraFrameRate), kCFAllocatorDefault));
    }
    return answer;
}

- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)streamProperties error:(NSError **)outError
{
    NSNumber *index = streamProperties.activeFormatIndex;
    NSDictionary *duration = streamProperties.frameDuration;

    if (index && (index.integerValue < 0 || (NSUInteger)index.integerValue >= _modeCount)) {
        if (outError)
            *outError = iceland_camera_stream_error(1, [NSString stringWithFormat:@"the stream has %lu format(s)",
                                                                                   (unsigned long)_modeCount]);
        return NO;
    }
    if (duration && CMTimeCompare(CMTimeMakeFromDictionary((__bridge CFDictionaryRef)duration),
                                  CMTimeMake(1, kIcelandCameraFrameRate)) != 0) {
        if (outError)
            *outError = iceland_camera_stream_error(2, @"the frame duration is fixed at 1/30 s");
        return NO;
    }
    if (index) {
        NSUInteger wanted = (NSUInteger)index.integerValue;
        // The pump reads the index on its queue: a change while streaming takes effect at the next picture.
        dispatch_sync(_queue, ^{
            self->_activeIndex = wanted;
        });
        iceland_camera_log("format %lu: %dx%d %s", (unsigned long)wanted, (int)kIcelandCameraModes[wanted].width,
                           (int)kIcelandCameraModes[wanted].height,
                           iceland_camera_mode_is_yuv(&kIcelandCameraModes[wanted]) ? "420v" : "BGRA");
    }
    return YES;
}

- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client
{
    iceland_camera_log("client pid %d authorized", (int)client.pid);
    iceland_camera_note(ICELAND_CAMERA_NOTE_CLIENT, (uint64_t)client.pid, 0);
    return YES;
}

- (BOOL)startStreamAndReturnError:(NSError **)outError
{
    __block BOOL started = NO;

    dispatch_sync(_queue, ^{
        started = [self startOnQueue];
    });
    if (!started) {
        NSString *reason = _failureReason;
        iceland_camera_log("stream start failed: %s", iceland_camera_text(reason));
        iceland_camera_note(ICELAND_CAMERA_NOTE_FAILURE, 1, 0);
        if (outError)
            *outError = iceland_camera_stream_error(3, reason ? reason : @"the stream did not start");
        return NO;
    }
    iceland_camera_log("stream start (mode %s, format %lu)", _patternMode ? "pattern" : "kernel", (unsigned long)_activeIndex);
    iceland_camera_note(ICELAND_CAMERA_NOTE_STREAM_START, _patternMode ? 1 : 0, 0);
    return YES;
}

- (BOOL)stopStreamAndReturnError:(NSError **)outError
{
    __block BOOL wasStreaming = NO;
    __block uint64_t served = 0;
    __block uint64_t torn = 0;

    (void)outError;
    dispatch_sync(_queue, ^{
        wasStreaming = self->_streaming;
        served = self->_served;
        torn = self->_torn;
        [self stopOnQueue];
    });
    if (wasStreaming) {
        iceland_camera_log("stream stop: frames served %llu, torn %llu; white balance red %d blue %d (of 256)",
                           (unsigned long long)served, (unsigned long long)torn, _whiteBalance.gain_red,
                           _whiteBalance.gain_blue);
        iceland_camera_note(ICELAND_CAMERA_NOTE_STREAM_STOP, served, torn);
    }
    return YES;
}

#pragma mark - Starting and stopping

// On the pump queue: the active format's pool, made at its first use and kept.
- (CVPixelBufferPoolRef)poolForActiveMode
{
    NSUInteger index = _activeIndex < _modeCount ? _activeIndex : 0;
    const IcelandCameraMode *mode = &kIcelandCameraModes[index];

    if (!_pools[index]) {
        NSDictionary *poolAttributes = @{ (id)kCVPixelBufferPoolMinimumBufferCountKey : @3 };
        NSDictionary *bufferAttributes = @{
            (id)kCVPixelBufferPixelFormatTypeKey : @(mode->pixelFormat),
            (id)kCVPixelBufferWidthKey : @(mode->width),
            (id)kCVPixelBufferHeightKey : @(mode->height),
            (id)kCVPixelBufferBytesPerRowAlignmentKey : @64,
            (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
        };
        CVPixelBufferPoolRef pool = NULL;
        CVReturn created = CVPixelBufferPoolCreate(kCFAllocatorDefault, (__bridge CFDictionaryRef)poolAttributes,
                                                   (__bridge CFDictionaryRef)bufferAttributes, &pool);
        if (created != kCVReturnSuccess || !pool)
            return NULL;
        _pools[index] = pool;
    }
    return _pools[index];
}

- (BOOL)startOnQueue
{
    if (_streaming)
        return YES;

    if (![self poolForActiveMode]) {
        _failureReason = @"no pixel buffer pool";
        return NO;
    }
    if (!_scratch && _modeCount > 1) {
        _scratch = malloc(ICELAND_RAW10_SCRATCH_BYTES);
        if (!_scratch) {
            _failureReason = @"no memory for the converter";
            return NO;
        }
    }

    _served = 0;
    _torn = 0;
    _patternFrame = 0;
    _reportedFailure = NO;

    if (!_patternMode) {
        iceland_camera_kernel_info info;
        BOOL ready = NO;

        if (iceland_camera_kernel_open(&_kernel) == 0) {
            BOOL mapped = NO;
            BOOL running = NO;

            if (iceland_camera_kernel_get_info(&_kernel, &info) == 0 && info.bytes_per_buffer > 0 && info.buffer_count > 0 &&
                iceland_camera_kernel_map(&_kernel, info.bytes_per_buffer, info.buffer_count) == 0) {
                mapped = YES;
                if (iceland_camera_kernel_start(&_kernel) == 0)
                    running = YES;
            }
            if (mapped && running) {
                ready = YES;
            } else {
                if (running)
                    iceland_camera_kernel_stop(&_kernel);
                if (mapped)
                    iceland_camera_kernel_unmap(&_kernel);
                iceland_camera_kernel_close(&_kernel);
            }
        }
        if (ready) {
            _kernelOpen = YES;
            _kernel.last_sequence = 0;
        } else {
            _patternMode = YES;
            iceland_camera_log("start: kernel service not usable, pattern mode");
        }
    }

    _streaming = YES;
    if (_patternMode) {
        _timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, _queue);
        if (!_timer) {
            _streaming = NO;
            _failureReason = @"no timer";
            return NO;
        }
        dispatch_source_set_timer(_timer, dispatch_time(DISPATCH_TIME_NOW, 0), NSEC_PER_SEC / kIcelandCameraFrameRate,
                                  NSEC_PER_MSEC);
        __weak IcelandCameraStreamSource *weakSelf = self;
        dispatch_source_set_event_handler(_timer, ^{
            [weakSelf pumpPattern];
        });
        dispatch_resume(_timer);
    } else {
        dispatch_async(_queue, ^{
            [self pumpKernel];
        });
    }
    return YES;
}

- (void)stopOnQueue
{
    _streaming = NO;
    if (_timer) {
        dispatch_source_cancel(_timer);
        _timer = nil;
    }
    if (_kernelOpen) {
        iceland_camera_kernel_stop(&_kernel);
        iceland_camera_kernel_unmap(&_kernel);
        iceland_camera_kernel_close(&_kernel);
        _kernelOpen = NO;
    }
}

#pragma mark - Producing pictures

// One frame into the pixel buffer of the active format; 0 = converted.
static int iceland_camera_convert(const uint8_t *raw, size_t stride, CVPixelBufferRef pixelBuffer,
                                  const IcelandCameraMode *mode, uint8_t *scratch, iceland_raw10_wb *wb)
{
    int result = 0;

    CVPixelBufferLockBaseAddress(pixelBuffer, 0);
    if (!iceland_camera_mode_is_yuv(mode)) {
        iceland_raw10_to_bgra_wb(raw, stride, CVPixelBufferGetBaseAddress(pixelBuffer),
                                 CVPixelBufferGetBytesPerRow(pixelBuffer), wb);
    } else if (!scratch || CVPixelBufferGetPlaneCount(pixelBuffer) != 2) {
        result = 1;
    } else {
        result = iceland_raw10_to_420v(raw, stride, CVPixelBufferGetBaseAddressOfPlane(pixelBuffer, 0),
                                       CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 0),
                                       CVPixelBufferGetBaseAddressOfPlane(pixelBuffer, 1),
                                       CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 1), (int)mode->width,
                                       (int)mode->height, scratch, wb);
    }
    CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);
    iceland_raw10_wb_update(wb);
    if (result == 0 && iceland_camera_mode_is_yuv(mode)) {
        CVBufferSetAttachment(pixelBuffer, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pixelBuffer, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pixelBuffer, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2,
                              kCVAttachmentMode_ShouldPropagate);
    }
    return result;
}

- (void)pumpKernel
{
    if (!_streaming || _patternMode)
        return;

    iceland_camera_kernel_frame frame;
    int waited = iceland_camera_kernel_wait(&_kernel, (uint32_t)kIcelandCameraWaitTimeoutMS, &frame);

    if (waited == ICELAND_CAMERA_KERNEL_TIMEOUT) {
        dispatch_async(_queue, ^{
            [self pumpKernel];
        });
        return;
    }
    if (waited != ICELAND_CAMERA_KERNEL_FRAME) {
        // Said once; the pump goes on asking every 100 ms, so a stream the driver brings back (or a call that fails
        // once) does not leave the client with a picture frozen for good. The client's stop still ends it.
        [self noteFailure:[NSString stringWithFormat:@"the kernel's wait answered %d", waited]];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), _queue, ^{
            [self pumpKernel];
        });
        return;
    }
    if (frame.width != ICELAND_RAW10_SENSOR_WIDTH || frame.height != ICELAND_RAW10_SENSOR_HEIGHT ||
        frame.stride < (uint64_t)(ICELAND_RAW10_SENSOR_WIDTH / 4 * ICELAND_RAW10_GROUP_BYTES)) {
        [self noteFailure:@"a frame of an unexpected geometry"];
    } else {
        const uint8_t *raw = iceland_camera_kernel_buffer(&_kernel, frame.index);
        CVPixelBufferPoolRef pool = [self poolForActiveMode];
        const IcelandCameraMode *mode = &kIcelandCameraModes[_activeIndex < _modeCount ? _activeIndex : 0];
        CVPixelBufferRef pixelBuffer = NULL;

        if (!raw) {
            [self noteFailure:@"a frame index outside the mapping"];
        } else if (!pool || CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pixelBuffer) != kCVReturnSuccess ||
                   !pixelBuffer) {
            [self noteFailure:@"no pixel buffer"];
        } else {
            if (iceland_camera_convert(raw, (size_t)frame.stride, pixelBuffer, mode, _scratch, &_whiteBalance) != 0)
                [self noteFailure:@"the converter refused the format"];
            // The driver writes this buffer again two frames on: a picture converted too late is not sent.
            else if (iceland_camera_kernel_torn(&_kernel, &frame))
                _torn++;
            else
                [self sendPixelBuffer:pixelBuffer sequence:frame.sequence];
            CVPixelBufferRelease(pixelBuffer);
        }
    }

    dispatch_async(_queue, ^{
        [self pumpKernel];
    });
}

- (void)pumpPattern
{
    CVPixelBufferPoolRef pool = [self poolForActiveMode];
    const IcelandCameraMode *mode = &kIcelandCameraModes[_activeIndex < _modeCount ? _activeIndex : 0];
    CVPixelBufferRef pixelBuffer = NULL;

    if (!_streaming)
        return;
    if (!pool || CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pixelBuffer) != kCVReturnSuccess ||
        !pixelBuffer) {
        [self noteFailure:@"no pixel buffer"];
        return;
    }
    CVPixelBufferLockBaseAddress(pixelBuffer, 0);
    if (!iceland_camera_mode_is_yuv(mode)) {
        iceland_camera_pattern_fill(CVPixelBufferGetBaseAddress(pixelBuffer), CVPixelBufferGetBytesPerRow(pixelBuffer),
                                    mode->width, mode->height, _patternFrame);
    } else if (CVPixelBufferGetPlaneCount(pixelBuffer) == 2) {
        // 420v pattern: a grey level that steps with the frame counter, no colour
        uint8_t *luma = CVPixelBufferGetBaseAddressOfPlane(pixelBuffer, 0);
        uint8_t *chroma = CVPixelBufferGetBaseAddressOfPlane(pixelBuffer, 1);
        const size_t lumaRow = CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 0);
        const size_t chromaRow = CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, 1);
        for (int32_t y = 0; y < mode->height; y++)
            memset(luma + (size_t)y * lumaRow, 16 + (int)((_patternFrame + (uint32_t)y / 8) % 220), (size_t)mode->width);
        for (int32_t y = 0; y < mode->height / 2; y++)
            memset(chroma + (size_t)y * chromaRow, 128, (size_t)mode->width);
    }
    CVPixelBufferUnlockBaseAddress(pixelBuffer, 0);
    _patternFrame++;
    [self sendPixelBuffer:pixelBuffer sequence:_patternFrame];
    CVPixelBufferRelease(pixelBuffer);
}

- (void)sendPixelBuffer:(CVPixelBufferRef)pixelBuffer sequence:(uint64_t)sequence
{
    CMVideoFormatDescriptionRef description = NULL;
    CMSampleBufferRef sampleBuffer = NULL;
    CMSampleTimingInfo timing;
    CMIOExtensionStream *stream = self.stream;
    OSStatus status;

    if (!stream) {
        [self noteFailure:@"no stream to send to"];
        return;
    }

    status = CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pixelBuffer, &description);
    if (status != noErr || !description) {
        [self noteFailure:[NSString stringWithFormat:@"no format description for a picture (%d)", (int)status]];
        return;
    }

    timing.duration = CMTimeMake(1, kIcelandCameraFrameRate);
    timing.presentationTimeStamp = CMClockGetTime(CMClockGetHostTimeClock());
    timing.decodeTimeStamp = kCMTimeInvalid;

    status = CMSampleBufferCreateReadyWithImageBuffer(kCFAllocatorDefault, pixelBuffer, description, &timing, &sampleBuffer);
    CFRelease(description);
    if (status != noErr || !sampleBuffer) {
        [self noteFailure:[NSString stringWithFormat:@"no sample buffer (%d)", (int)status]];
        return;
    }

    // The sender returns nothing: a picture no client takes is dropped by the stream itself.
    [stream sendSampleBuffer:sampleBuffer
               discontinuity:CMIOExtensionStreamDiscontinuityFlagNone
       hostTimeInNanoseconds:clock_gettime_nsec_np(CLOCK_UPTIME_RAW)];
    CFRelease(sampleBuffer);

    _served++;
    if (_served == 1 || _served % kIcelandCameraLogEvery == 0) {
        iceland_camera_log("frames served %llu (kernel seq %llu, torn %llu, format %lu, white balance red %d blue %d)",
                           (unsigned long long)_served, (unsigned long long)sequence, (unsigned long long)_torn,
                           (unsigned long)_activeIndex, _whiteBalance.gain_red, _whiteBalance.gain_blue);
        iceland_camera_note(ICELAND_CAMERA_NOTE_FRAMES, _served, sequence);
    }
}

- (void)noteFailure:(NSString *)reason
{
    if (_reportedFailure)
        return;
    _reportedFailure = YES;
    iceland_camera_log("stream: %s", iceland_camera_text(reason));
    iceland_camera_note(ICELAND_CAMERA_NOTE_FAILURE, 2, _served);
}

@end
