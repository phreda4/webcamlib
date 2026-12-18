// ============================================================================
// webcam_mac.m - Backend macOS (AVFoundation)
//
// Una camara = una sesion AVCaptureSession con un AVCaptureVideoDataOutput. El delegate
// (cola serie) guarda el ultimo CMSampleBuffer; webcam_capture() lo toma y bloquea su
// CVPixelBuffer en memoria: el puntero entregado es zero-copy hasta webcam_release_frame().
//
// Formatos (AVFoundation convierte el formato de pixel por nosotros):
//   YUYV  -> 'yuvs' nativo (zero-copy); si no, 'UYVY' + intercambio de bytes (copia)
//   UYVY  -> '2vuy' nativo (zero-copy)
//   NV12  -> '420v'/'420f': los planos de un CVPixelBuffer no son contiguos -> copia
//   BGR32 -> 'BGRA' nativo (zero-copy)
//   RGB24/RGB32/BGR24 -> 'BGRA' (o UYVY) + conversion por software
//   YUV420 (I420) y MJPEG: no disponibles (AVFoundation entrega el MJPEG ya decodificado)
//
// Controles: AVFoundation no expone brillo/contraste/exposicion/etc. de camaras UVC en macOS
// (harian falta IOKit/UVC). Todas las funciones de controles devuelven WEBCAM_ERR_UNSUPPORTED.
// ============================================================================
#ifdef __APPLE__

#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include "webcam_internal.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BAD_FRAMES 8

enum { MODE_ZEROCOPY = 0, MODE_SWAP_UYVY, MODE_PACK_NV12, MODE_CONVERT };

static const OSType kFmtYUYV  = kCVPixelFormatType_422YpCbCr8_yuvs;
static const OSType kFmtUYVY  = kCVPixelFormatType_422YpCbCr8;
static const OSType kFmtNV12v = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
static const OSType kFmtNV12f = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
static const OSType kFmtBGRA  = kCVPixelFormatType_32BGRA;

/* ── Helpers ───────────────────────────────────────────────────────────── */

static NSArray<AVCaptureDevice *> *video_devices(void) {
    NSMutableArray<AVCaptureDeviceType> *types =
        [NSMutableArray arrayWithObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
    if (@available(macOS 14.0, *)) {
        [types addObject:AVCaptureDeviceTypeExternal];
        [types addObject:AVCaptureDeviceTypeContinuityCamera];
    } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
    }
    AVCaptureDeviceDiscoverySession *ds =
        [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
                                                               mediaType:AVMediaTypeVideo
                                                                position:AVCaptureDevicePositionUnspecified];
    return ds.devices;
}

static int ensure_camera_access(void) {
    AVAuthorizationStatus st = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
    if (st == AVAuthorizationStatusAuthorized) return WEBCAM_OK;
    if (st == AVAuthorizationStatusNotDetermined) {
        /* Muestra el dialogo del sistema y espera la respuesta (hasta 60 s) */
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block BOOL granted = NO;
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo
                                 completionHandler:^(BOOL g) { granted = g; dispatch_semaphore_signal(sem); }];
        long timedout = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC));
        return (!timedout && granted) ? WEBCAM_OK : WEBCAM_ERR_PERMISSION;
    }
    return WEBCAM_ERR_PERMISSION;   /* Denied / Restricted */
}

static BOOL list_contains(NSArray<NSNumber *> *a, OSType t) {
    for (NSNumber *n in a)
        if ((OSType)n.unsignedIntValue == t) return YES;
    return NO;
}

static double max_fps(AVCaptureDeviceFormat *f) {
    double best = 0;
    for (AVFrameRateRange *r in f.videoSupportedFrameRateRanges)
        if (r.maxFrameRate > best) best = r.maxFrameRate;
    return best;
}

/* ── Implementacion de la camara ───────────────────────────────────────── */

@interface WebcamImpl : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate> {
@public
    int deviceIndex, reqW, reqH, timeoutMs;
    WebcamPixelFormat reqFormat;
    WebcamPixelFormat format;         /* formato que ve el usuario */
    WebcamPixelFormat nativeFormat;   /* formato que entrega AVFoundation */
    int mode;
    OSType cvFormat;
    int actualW, actualH, lastStride;
    unsigned char *conv;
    size_t convSize;
    CMSampleBufferRef latest;         /* ultimo frame recibido (retenido) */
    CMSampleBufferRef held;           /* frame entregado al usuario (retenido) */
    CVPixelBufferRef heldPixels;      /* ... con su base address bloqueada */
    BOOL running;
    BOOL configLocked;                /* dispositivo bloqueado para configuracion */
}
@property(nonatomic, strong) AVCaptureSession *session;
@property(nonatomic, strong) AVCaptureDevice *device;
@property(nonatomic, strong) AVCaptureVideoDataOutput *output;
@property(nonatomic, strong) dispatch_queue_t queue;
@property(nonatomic, strong) NSCondition *cond;
- (int)start;
- (void)stop;
- (int)capture:(WebcamFrame *)frame;
- (void)releaseHeld;
@end

@implementation WebcamImpl

- (instancetype)init {
    if ((self = [super init])) {
        _cond = [[NSCondition alloc] init];
        timeoutMs = WEBCAM_DEFAULT_TIMEOUT_MS;
    }
    return self;
}

- (void)captureOutput:(AVCaptureOutput *)captureOutput
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
           fromConnection:(AVCaptureConnection *)connection {
    CFRetain(sampleBuffer);
    [self.cond lock];
    if (latest) CFRelease(latest);
    latest = sampleBuffer;
    [self.cond signal];
    [self.cond unlock];
}

- (void)releaseHeld {
    if (heldPixels) { CVPixelBufferUnlockBaseAddress(heldPixels, kCVPixelBufferLock_ReadOnly); heldPixels = NULL; }
    if (held)       { CFRelease(held); held = NULL; }
}

/* Elige cvFormat / modo segun el formato pedido y lo que ofrece el output */
- (int)negotiate:(NSArray<NSNumber *> *)avail {
    WebcamPixelFormat want = reqFormat;
    switch (want) {
        case WEBCAM_FMT_YUYV:
            if (list_contains(avail, kFmtYUYV))      { cvFormat = kFmtYUYV; mode = MODE_ZEROCOPY;   nativeFormat = WEBCAM_FMT_YUYV; }
            else if (list_contains(avail, kFmtUYVY)) { cvFormat = kFmtUYVY; mode = MODE_SWAP_UYVY;  nativeFormat = WEBCAM_FMT_UYVY; }
            else return WEBCAM_ERR_FORMAT;
            format = WEBCAM_FMT_YUYV;
            break;
        case WEBCAM_FMT_UYVY:
            if (!list_contains(avail, kFmtUYVY)) return WEBCAM_ERR_FORMAT;
            cvFormat = kFmtUYVY; mode = MODE_ZEROCOPY; nativeFormat = format = WEBCAM_FMT_UYVY;
            break;
        case WEBCAM_FMT_NV12:
            if (list_contains(avail, kFmtNV12v))      cvFormat = kFmtNV12v;
            else if (list_contains(avail, kFmtNV12f)) cvFormat = kFmtNV12f;
            else return WEBCAM_ERR_FORMAT;
            mode = MODE_PACK_NV12; nativeFormat = format = WEBCAM_FMT_NV12;
            break;
        case WEBCAM_FMT_BGR32:
            if (!list_contains(avail, kFmtBGRA)) return WEBCAM_ERR_FORMAT;
            cvFormat = kFmtBGRA; mode = MODE_ZEROCOPY; nativeFormat = format = WEBCAM_FMT_BGR32;
            break;
        case WEBCAM_FMT_RGB24: case WEBCAM_FMT_RGB32: case WEBCAM_FMT_BGR24:
            if (list_contains(avail, kFmtBGRA))      { cvFormat = kFmtBGRA; nativeFormat = WEBCAM_FMT_BGR32; }
            else if (list_contains(avail, kFmtUYVY)) { cvFormat = kFmtUYVY; nativeFormat = WEBCAM_FMT_UYVY; }
            else return WEBCAM_ERR_FORMAT;
            mode = MODE_CONVERT; format = want;
            break;
        default:   /* YUV420 (I420) y MJPEG */
            return WEBCAM_ERR_UNSUPPORTED;
    }
    return WEBCAM_OK;
}

/* Reserva el buffer de trabajo para las dimensiones actuales */
- (int)allocConv {
    size_t n = 0;
    int w = actualW, h = actualH;
    if (mode == MODE_SWAP_UYVY)     n = (size_t)w * (size_t)h * 2u;
    else if (mode == MODE_PACK_NV12) n = (size_t)w * (size_t)h + (size_t)w * (size_t)((h + 1) / 2);
    else if (mode == MODE_CONVERT)   n = webcam_convert_size(w, h, format);
    if (n == convSize) return WEBCAM_OK;
    free(conv);
    conv = NULL; convSize = 0;
    if (n == 0) return WEBCAM_OK;
    conv = (unsigned char *)malloc(n);
    if (!conv) return WEBCAM_ERR_NOMEM;
    convSize = n;
    return WEBCAM_OK;
}

- (void)unlockConfig {
    if (configLocked) {
        [self.device unlockForConfiguration];
        configLocked = NO;
    }
}

/* Garantiza que el buffer de trabajo tenga al menos n bytes */
- (int)ensureConv:(size_t)n {
    if (n <= convSize) return WEBCAM_OK;
    unsigned char *p = (unsigned char *)realloc(conv, n);
    if (!p) return WEBCAM_ERR_NOMEM;
    conv = p; convSize = n;
    return WEBCAM_OK;
}

/* Activa el AVCaptureDeviceFormat mas cercano a la resolucion pedida (a ~30 fps) */
- (int)selectActiveFormat {
    AVCaptureDeviceFormat *best = nil;
    int bestDist = INT_MAX;
    double bestFps = 0;

    for (AVCaptureDeviceFormat *f in self.device.formats) {
        CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(f.formatDescription);
        int dist = abs((int)d.width - reqW) + abs((int)d.height - reqH);
        double fps = max_fps(f);
        if (!best || dist < bestDist || (dist == bestDist && fps > bestFps)) {
            best = f; bestDist = dist; bestFps = fps;
        }
    }
    if (!best) return WEBCAM_ERR_FORMAT;

    NSError *err = nil;
    if (![self.device lockForConfiguration:&err]) return WEBCAM_ERR_BUSY;
    configLocked = YES;     /* se desbloquea en -unlockConfig, tras startRunning */
    @try {
        self.device.activeFormat = best;

        double target = bestFps;
        for (AVFrameRateRange *r in best.videoSupportedFrameRateRanges)
            if (r.minFrameRate <= 30.0 && 30.0 <= r.maxFrameRate) { target = 30.0; break; }
        if (target >= 1.0) {
            CMTime dur = CMTimeMake(1, (int32_t)(target + 0.5));
            self.device.activeVideoMinFrameDuration = dur;
            self.device.activeVideoMaxFrameDuration = dur;
        }
    } @catch (NSException *ex) {
        /* frame rate no aceptado: se usa el que traiga el formato */
    }

    CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(self.device.activeFormat.formatDescription);
    actualW = (int)d.width;
    actualH = (int)d.height;
    return WEBCAM_OK;
}

- (int)start {
    int rc = ensure_camera_access();
    if (rc != WEBCAM_OK) return rc;

    NSArray<AVCaptureDevice *> *devs = video_devices();
    if (deviceIndex < 0 || deviceIndex >= (int)devs.count) return WEBCAM_ERR_NO_DEVICE;
    self.device = devs[(NSUInteger)deviceIndex];
    if (![self.device isConnected]) return WEBCAM_ERR_DISCONNECTED;

    NSError *err = nil;
    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:self.device error:&err];
    if (!input)
        return (err.code == AVErrorDeviceInUseByAnotherApplication) ? WEBCAM_ERR_BUSY : WEBCAM_ERR_NO_DEVICE;

    self.session = [[AVCaptureSession alloc] init];
    self.output = [[AVCaptureVideoDataOutput alloc] init];
    self.output.alwaysDiscardsLateVideoFrames = YES;

    [self.session beginConfiguration];
    if (![self.session canAddInput:input] || ![self.session canAddOutput:self.output]) {
        [self.session commitConfiguration];
        return WEBCAM_ERR_IO;
    }
    [self.session addInput:input];
    [self.session addOutput:self.output];
    /* macOS no tiene AVCaptureSessionPresetInputPriority: el activeFormat del dispositivo se
     * respeta si se fija con el dispositivo bloqueado y se desbloquea DESPUES de startRunning. */
    [self.session commitConfiguration];

    if ((rc = [self selectActiveFormat]) != WEBCAM_OK) return rc;
    if ((rc = [self negotiate:self.output.availableVideoCVPixelFormatTypes]) != WEBCAM_OK) return rc;
    if ((rc = [self allocConv]) != WEBCAM_OK) return rc;

    self.output.videoSettings = @{ (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(cvFormat) };
    self.queue = dispatch_queue_create("webcamlib.capture", DISPATCH_QUEUE_SERIAL);
    [self.output setSampleBufferDelegate:self queue:self.queue];

    [self.session startRunning];
    [self unlockConfig];   /* recien ahora: asi la sesion no restablece el formato elegido */
    running = YES;
    lastStride = 0;
    return WEBCAM_OK;
}

- (void)stop {
    running = NO;
    [self unlockConfig];
    if (self.output) [self.output setSampleBufferDelegate:nil queue:nil];
    if (self.session) [self.session stopRunning];
    [self releaseHeld];

    [self.cond lock];
    if (latest) { CFRelease(latest); latest = NULL; }
    [self.cond unlock];

    free(conv);
    conv = NULL; convSize = 0;
    self.output = nil;
    self.session = nil;
    self.queue = nil;
    self.device = nil;
}

- (int)capture:(WebcamFrame *)frame {
    [self releaseHeld];                       /* el frame anterior deja de ser valido */
    if (!running || !self.device.isConnected) return WEBCAM_ERR_DISCONNECTED;

    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:(NSTimeInterval)timeoutMs / 1000.0];
    int bad = 0;

    for (;;) {
        CMSampleBufferRef sb = NULL;
        [self.cond lock];
        while (latest == NULL) {
            if (![self.cond waitUntilDate:deadline]) break;
        }
        sb = latest;
        latest = NULL;
        [self.cond unlock];

        if (!sb) return self.device.isConnected ? WEBCAM_ERR_TIMEOUT : WEBCAM_ERR_DISCONNECTED;

        CVPixelBufferRef pb = CMSampleBufferGetImageBuffer(sb);
        if (!pb || CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
            CFRelease(sb);
            if (++bad >= MAX_BAD_FRAMES) return WEBCAM_ERR_IO;
            continue;
        }

        int w = (int)CVPixelBufferGetWidth(pb), h = (int)CVPixelBufferGetHeight(pb);
        if (w != actualW || h != actualH) {   /* la camara cambio de resolucion */
            actualW = w; actualH = h;
            if ([self allocConv] != WEBCAM_OK) {
                CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                CFRelease(sb);
                return WEBCAM_ERR_NOMEM;
            }
        }

        CMTime pts = CMSampleBufferGetPresentationTimeStamp(sb);
        double secs = CMTIME_IS_VALID(pts) ? CMTimeGetSeconds(pts) : 0.0;
        uint64_t ts = secs > 0.0 ? (uint64_t)(secs * 1000.0) : 0;

        int rc = WEBCAM_OK;
        BOOL keep = NO;   /* 1 = se entrega el puntero del driver (zero-copy) */

        switch (mode) {
            case MODE_ZEROCOPY: {
                int stride = (int)CVPixelBufferGetBytesPerRow(pb);
                int tight = w * webcam_internal_bpp(nativeFormat);
                const unsigned char *base = (const unsigned char *)CVPixelBufferGetBaseAddress(pb);
                if (stride == tight) {
                    frame->data = base;                       /* ZERO-COPY */
                    frame->size = stride * h;
                    lastStride = stride;
                    keep = YES;
                } else if ((rc = [self ensureConv:(size_t)tight * (size_t)h]) == WEBCAM_OK) {
                    /* Filas con relleno: se compactan para los bindings que asumen stride = w*bpp */
                    for (int y = 0; y < h; y++)
                        memcpy(conv + (size_t)y * (size_t)tight, base + (size_t)y * (size_t)stride, (size_t)tight);
                    frame->data = conv; frame->size = tight * h; lastStride = tight;
                }
                break;
            }
            case MODE_SWAP_UYVY: {
                webcam_internal_uyvy_to_yuyv((const unsigned char *)CVPixelBufferGetBaseAddress(pb),
                                             (int)CVPixelBufferGetBytesPerRow(pb), w, h, conv);
                frame->data = conv; frame->size = w * h * 2; lastStride = w * 2;
                break;
            }
            case MODE_PACK_NV12: {
                if (!CVPixelBufferIsPlanar(pb) || CVPixelBufferGetPlaneCount(pb) < 2) { rc = WEBCAM_ERR_FORMAT; break; }
                webcam_internal_pack_nv12((const unsigned char *)CVPixelBufferGetBaseAddressOfPlane(pb, 0),
                                          (int)CVPixelBufferGetBytesPerRowOfPlane(pb, 0),
                                          (const unsigned char *)CVPixelBufferGetBaseAddressOfPlane(pb, 1),
                                          (int)CVPixelBufferGetBytesPerRowOfPlane(pb, 1), w, h, conv);
                frame->data = conv; frame->size = (int)(convSize); lastStride = w;
                break;
            }
            default: {   /* MODE_CONVERT */
                int stride = (int)CVPixelBufferGetBytesPerRow(pb);
                WebcamSrc in = { (const unsigned char *)CVPixelBufferGetBaseAddress(pb), w, h, stride * h,
                                 nativeFormat, stride };
                rc = webcam_internal_convert(&in, format, conv, convSize);
                frame->data = conv; frame->size = (int)convSize;
                lastStride = w * webcam_internal_bpp(format);
                break;
            }
        }

        if (rc != WEBCAM_OK) {
            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            CFRelease(sb);
            if (++bad >= MAX_BAD_FRAMES) return rc;
            continue;
        }

        if (keep) {                       /* conservar el buffer bloqueado hasta release_frame */
            held = sb;
            heldPixels = pb;
        } else {                          /* ya se copio: liberar ahora */
            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            CFRelease(sb);
        }
        frame->width = w;
        frame->height = h;
        frame->format = format;
        frame->timestamp_ms = ts;
        return WEBCAM_OK;
    }
}

@end

/* ── API publica ───────────────────────────────────────────────────────── */

static WebcamImpl *impl(Webcam *cam) { return (__bridge WebcamImpl *)cam; }

WEBCAM_API WebcamInfo *webcam_list_devices(int *count) {
    if (!count) { webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG); return NULL; }
    *count = 0;
    @autoreleasepool {
        NSArray<AVCaptureDevice *> *devs = video_devices();
        if (devs.count == 0) return NULL;
        WebcamInfo *list = (WebcamInfo *)calloc(devs.count, sizeof(WebcamInfo));
        if (!list) { webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }
        for (NSUInteger i = 0; i < devs.count; i++) {
            list[i].index = (int)i;
            snprintf(list[i].name, sizeof list[i].name, "%s", devs[i].localizedName.UTF8String ?: "");
            snprintf(list[i].path, sizeof list[i].path, "%s", devs[i].uniqueID.UTF8String ?: "");
        }
        *count = (int)devs.count;
        return list;
    }
}

WebcamCapabilities *webcam_internal_query_capabilities(int device_index, int extended) {
    @autoreleasepool {
        NSArray<AVCaptureDevice *> *devs = video_devices();
        if (device_index < 0 || device_index >= (int)devs.count) {
            webcam_internal_set_error(WEBCAM_ERR_NO_DEVICE);
            return NULL;
        }
        AVCaptureDevice *dev = devs[(NSUInteger)device_index];

        /* AVFoundation convierte el formato de pixel, asi que cada modo (resolucion, fps) de la
         * camara se puede pedir en varios formatos. API original: solo YUYV. */
        static const WebcamPixelFormat k_ext[] = { WEBCAM_FMT_YUYV, WEBCAM_FMT_UYVY, WEBCAM_FMT_NV12, WEBCAM_FMT_BGR32 };
        int nfmt = extended ? 4 : 1;

        size_t cap = dev.formats.count * 4 + 4, n = 0;
        WebcamFormatInfo *fmts = (WebcamFormatInfo *)malloc(cap * sizeof *fmts);
        WebcamCapabilities *caps = (WebcamCapabilities *)calloc(1, sizeof *caps);
        if (!fmts || !caps) { free(fmts); free(caps); webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }
        caps->min_width = caps->min_height = INT_MAX;

        for (AVCaptureDeviceFormat *f in dev.formats) {
            CMVideoDimensions d = CMVideoFormatDescriptionGetDimensions(f.formatDescription);
            int fps = (int)(max_fps(f) + 0.5);
            if (fps <= 0) fps = 30;
            for (int k = 0; k < nfmt; k++) {
                BOOL dup = NO;
                for (size_t j = 0; j < n && !dup; j++)
                    dup = fmts[j].format == k_ext[k] && fmts[j].width == d.width &&
                          fmts[j].height == d.height && fmts[j].fps == fps;
                if (dup || n >= cap) continue;
                fmts[n].format = k_ext[k]; fmts[n].width = d.width; fmts[n].height = d.height; fmts[n].fps = fps;
                n++;
            }
            if (d.width  > caps->max_width)  caps->max_width  = d.width;
            if (d.height > caps->max_height) caps->max_height = d.height;
            if (d.width  < caps->min_width)  caps->min_width  = d.width;
            if (d.height < caps->min_height) caps->min_height = d.height;
        }
        if (n == 0) { free(fmts); free(caps); webcam_internal_set_error(WEBCAM_ERR_FORMAT); return NULL; }
        caps->formats = fmts;
        caps->format_count = (int)n;
        return caps;
    }
}

WEBCAM_API Webcam *webcam_open(int width, int height, int device_index, WebcamPixelFormat format) {
    if (width <= 0 || height <= 0 || device_index < 0) {
        webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
        return NULL;
    }
    @autoreleasepool {
        WebcamImpl *w = [[WebcamImpl alloc] init];
        w->deviceIndex = device_index;
        w->reqW = width; w->reqH = height; w->reqFormat = format;

        int rc = [w start];
        if (rc != WEBCAM_OK) {
            [w stop];
            webcam_internal_set_error(rc);
            return NULL;
        }
        webcam_internal_set_error(WEBCAM_OK);
        return (Webcam *)CFBridgingRetain(w);
    }
}

WEBCAM_API int webcam_reopen(Webcam *cam) {
    if (!cam) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    @autoreleasepool {
        WebcamImpl *w = impl(cam);
        [w stop];
        int rc = [w start];
        if (rc != WEBCAM_OK) { [w stop]; return webcam_internal_set_error(rc); }
        return WEBCAM_OK;
    }
}

WEBCAM_API void webcam_close(Webcam *cam) {
    if (!cam) return;
    @autoreleasepool {
        [impl(cam) stop];
        (void)CFBridgingRelease(cam);
    }
}

WEBCAM_API int webcam_set_timeout(Webcam *cam, int timeout_ms) {
    if (!cam || timeout_ms < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    impl(cam)->timeoutMs = timeout_ms;
    return WEBCAM_OK;
}

WEBCAM_API int webcam_capture(Webcam *cam, WebcamFrame *frame) {
    if (!cam || !frame) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    @autoreleasepool {
        int rc = [impl(cam) capture:frame];
        return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
    }
}

WEBCAM_API void webcam_release_frame(Webcam *cam) {
    if (cam) [impl(cam) releaseHeld];
}

WEBCAM_API int webcam_get_actual_width(Webcam *cam)  { return cam ? impl(cam)->actualW : 0; }
WEBCAM_API int webcam_get_actual_height(Webcam *cam) { return cam ? impl(cam)->actualH : 0; }
WEBCAM_API WebcamPixelFormat webcam_get_format(Webcam *cam) { return cam ? impl(cam)->format : WEBCAM_FMT_YUYV; }
WEBCAM_API int webcam_get_stride(Webcam *cam) { return cam ? impl(cam)->lastStride : 0; }

/* ── Controles (no soportados en macOS, ver cabecera del archivo) ──────── */

WEBCAM_API int webcam_get_parameter_range(Webcam *cam, WebcamParameter param, WebcamParamRange *range) {
    (void)param; (void)range;
    return webcam_internal_set_error(cam ? WEBCAM_ERR_UNSUPPORTED : WEBCAM_ERR_INVALID_ARG);
}

WEBCAM_API int webcam_get_parameter_ex(Webcam *cam, WebcamParameter param, long *value) {
    (void)param; (void)value;
    return webcam_internal_set_error(cam ? WEBCAM_ERR_UNSUPPORTED : WEBCAM_ERR_INVALID_ARG);
}

WEBCAM_API long webcam_get_parameter(Webcam *cam, WebcamParameter param) {
    (void)cam; (void)param;
    return -1;
}

WEBCAM_API int webcam_set_parameter(Webcam *cam, WebcamParameter param, long value) {
    (void)param; (void)value;
    return webcam_internal_set_error(cam ? WEBCAM_ERR_UNSUPPORTED : WEBCAM_ERR_INVALID_ARG);
}

WEBCAM_API int webcam_set_auto(Webcam *cam, WebcamParameter param, int is_auto) {
    (void)param; (void)is_auto;
    return webcam_internal_set_error(cam ? WEBCAM_ERR_UNSUPPORTED : WEBCAM_ERR_INVALID_ARG);
}

#endif /* __APPLE__ */
