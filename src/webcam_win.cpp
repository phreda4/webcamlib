// ============================================================================
// webcam_win.cpp - Backend Windows (Media Foundation)
// ============================================================================
#ifdef _WIN32

#include "webcam_internal.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <strmif.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "strmiids.lib")

#define MAX_BAD_FRAMES 8

/* Compatibilidad con la libreria original: WEBCAM_FMT_RGB24/RGB32 se entregaban con el orden
 * nativo de Media Foundation (B,G,R[,X], DIB). Poner 0 para obtener R,G,B canonico por
 * conversion por software. */
#ifndef WEBCAM_LEGACY_WIN_RGB
#define WEBCAM_LEGACY_WIN_RGB 1
#endif

template <class T> static void SafeRelease(T **pp) {
    if (*pp) { (*pp)->Release(); *pp = NULL; }
}

/* COM balanceado dentro de cada llamada (los objetos MF son agiles: siguen validos). */
struct ComScope {
    bool inited;
    ComScope() { inited = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)); }
    ~ComScope() { if (inited) CoUninitialize(); }
};

struct Webcam {
    IMFSourceReader  *reader;
    IAMVideoProcAmp  *procAmp;
    IAMCameraControl *camControl;
    bool              mf_started;

    int device_index;
    int req_width, req_height;
    WebcamPixelFormat req_format;

    int actual_width, actual_height;
    WebcamPixelFormat format;          /* formato que ve el usuario */
    WebcamPixelFormat native_format;   /* formato que entrega MF */
    int native_stride;                 /* con signo; negativo = bottom-up */
    int last_stride;                   /* stride del ultimo frame entregado */
    bool soft_convert;
    WebcamPixelFormat conv_target;     /* destino de la conversion por software */

    IMFSample      *current_sample;
    IMFMediaBuffer *current_buffer;
    IMF2DBuffer    *current_2d;
    bool            locked;

    unsigned char *conv;
    size_t         conv_size;
    int            timeout_ms;
};

/* ── Helpers ───────────────────────────────────────────────────────────── */

static int hr_to_err(HRESULT hr) {
    if (hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) ||
        hr == HRESULT_FROM_WIN32(ERROR_BUSY)) return WEBCAM_ERR_BUSY;
    if (hr == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) ||
        hr == HRESULT_FROM_WIN32(ERROR_DEVICE_REMOVED) ||
        hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)
#ifdef MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED
        || hr == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED
#endif
        ) return WEBCAM_ERR_DISCONNECTED;
    if (hr == E_OUTOFMEMORY)  return WEBCAM_ERR_NOMEM;
    if (hr == E_INVALIDARG || hr == E_NOTIMPL || hr == MF_E_INVALIDMEDIATYPE ||
        hr == MF_E_INVALIDREQUEST) return WEBCAM_ERR_UNSUPPORTED;
    return WEBCAM_ERR_IO;
}

/* Copia UTF-8 truncando en limite de caracter y siempre terminando en NUL */
static void wchar_to_utf8(const WCHAR *src, char *dst, int max_len) {
    if (!dst || max_len <= 0) return;
    dst[0] = '\0';
    if (!src) return;
    char tmp[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, tmp, (int)sizeof tmp, NULL, NULL);
    if (n <= 0) tmp[0] = '\0', n = 1;
    int len = n - 1;                       /* sin NUL */
    if (len > max_len - 1) {
        len = max_len - 1;
        while (len > 0 && (((unsigned char)tmp[len]) & 0xC0) == 0x80) len--;   /* no partir UTF-8 */
    }
    memcpy(dst, tmp, (size_t)len);
    dst[len] = '\0';
}

/* RGB24/RGB32 "R,G,B" canonico no existe en MF (sus tipos son B,G,R). Con la compatibilidad
 * legacy, RGB24/RGB32 se piden directamente a MF y se entregan en su orden nativo. */
static bool fmt_to_guid(WebcamPixelFormat f, GUID *g) {
    switch (f) {
#if WEBCAM_LEGACY_WIN_RGB
        case WEBCAM_FMT_RGB24:
#endif
        case WEBCAM_FMT_BGR24:  *g = MFVideoFormat_RGB24; return true;   /* en memoria: B,G,R */
#if WEBCAM_LEGACY_WIN_RGB
        case WEBCAM_FMT_RGB32:
#endif
        case WEBCAM_FMT_BGR32:  *g = MFVideoFormat_RGB32; return true;   /* en memoria: B,G,R,X */
        case WEBCAM_FMT_YUYV:   *g = MFVideoFormat_YUY2;  return true;
        case WEBCAM_FMT_YUV420: *g = MFVideoFormat_I420;  return true;
        case WEBCAM_FMT_NV12:   *g = MFVideoFormat_NV12;  return true;
        case WEBCAM_FMT_MJPEG:  *g = MFVideoFormat_MJPG;  return true;
        default:                return false;
    }
}

static bool guid_to_fmt(const GUID &s, WebcamPixelFormat *out) {
#if WEBCAM_LEGACY_WIN_RGB
    if      (IsEqualGUID(s, MFVideoFormat_RGB24)) *out = WEBCAM_FMT_RGB24;
    else if (IsEqualGUID(s, MFVideoFormat_RGB32)) *out = WEBCAM_FMT_RGB32;
#else
    if      (IsEqualGUID(s, MFVideoFormat_RGB24)) *out = WEBCAM_FMT_BGR24;
    else if (IsEqualGUID(s, MFVideoFormat_RGB32)) *out = WEBCAM_FMT_BGR32;
#endif
    else if (IsEqualGUID(s, MFVideoFormat_YUY2))  *out = WEBCAM_FMT_YUYV;
    else if (IsEqualGUID(s, MFVideoFormat_I420))  *out = WEBCAM_FMT_YUV420;
    else if (IsEqualGUID(s, MFVideoFormat_NV12))  *out = WEBCAM_FMT_NV12;
    else if (IsEqualGUID(s, MFVideoFormat_MJPG))  *out = WEBCAM_FMT_MJPEG;
    else return false;
    return true;
}

/* 1 si ambos formatos tienen los mismos bytes en memoria en esta plataforma */
static bool same_layout(WebcamPixelFormat a, WebcamPixelFormat b) {
    if (a == b) return true;
#if WEBCAM_LEGACY_WIN_RGB
    if ((a == WEBCAM_FMT_RGB24 || a == WEBCAM_FMT_BGR24) && (b == WEBCAM_FMT_RGB24 || b == WEBCAM_FMT_BGR24)) return true;
    if ((a == WEBCAM_FMT_RGB32 || a == WEBCAM_FMT_BGR32) && (b == WEBCAM_FMT_RGB32 || b == WEBCAM_FMT_BGR32)) return true;
#endif
    return false;
}

/* Destino de la conversion por software para el formato pedido */
static WebcamPixelFormat soft_target(WebcamPixelFormat want) {
#if WEBCAM_LEGACY_WIN_RGB
    if (want == WEBCAM_FMT_RGB24) return WEBCAM_FMT_BGR24;   /* mismo orden que daria MF nativo */
    if (want == WEBCAM_FMT_RGB32) return WEBCAM_FMT_BGR32;
#endif
    return want;
}

static int ratio_to_fps(IMFMediaType *t) {
    UINT32 n = 0, d = 1;
    if (FAILED(MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &n, &d)) || n == 0 || d == 0) return 30;
    return (int)((n + d / 2) / d);
}

static HRESULT enum_devices(IMFActivate ***pp, UINT32 *count) {
    IMFAttributes *cfg = NULL;
    HRESULT hr = MFCreateAttributes(&cfg, 1);
    if (FAILED(hr)) return hr;
    cfg->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    hr = MFEnumDeviceSources(cfg, pp, count);
    cfg->Release();
    return hr;
}

static void free_devices(IMFActivate **devs, UINT32 count) {
    for (UINT32 i = 0; i < count; i++) SafeRelease(&devs[i]);
    CoTaskMemFree(devs);
}

extern "C" {

/* ── Enumeracion ───────────────────────────────────────────────────────── */

WEBCAM_API WebcamInfo* webcam_list_devices(int *count) {
    if (!count) { webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG); return NULL; }
    *count = 0;

    ComScope com;
    if (FAILED(MFStartup(MF_VERSION))) { webcam_internal_set_error(WEBCAM_ERR_IO); return NULL; }

    IMFActivate **devs = NULL;
    UINT32 n = 0;
    WebcamInfo *list = NULL;

    if (SUCCEEDED(enum_devices(&devs, &n)) && n > 0) {
        list = (WebcamInfo*)calloc(n, sizeof(WebcamInfo));
        if (list) {
            for (UINT32 i = 0; i < n; i++) {
                WCHAR *name = NULL, *sym = NULL;
                list[i].index = (int)i;
                devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, NULL);
                devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &sym, NULL);
                wchar_to_utf8(name, list[i].name, (int)sizeof list[i].name);
                wchar_to_utf8(sym,  list[i].path, (int)sizeof list[i].path);
                if (name) CoTaskMemFree(name);
                if (sym)  CoTaskMemFree(sym);
            }
            *count = (int)n;
        } else webcam_internal_set_error(WEBCAM_ERR_NOMEM);
    }
    if (devs) free_devices(devs, n);
    MFShutdown();
    return list;
}

/* ── Capacidades ───────────────────────────────────────────────────────── */

/* Activa el dispositivo `index`. El caller libera *src. */
static int activate_device(int index, IMFMediaSource **src) {
    IMFActivate **devs = NULL;
    UINT32 n = 0;
    HRESULT hr = enum_devices(&devs, &n);
    if (FAILED(hr)) return WEBCAM_ERR_IO;
    if (index < 0 || (UINT32)index >= n) { free_devices(devs, n); return WEBCAM_ERR_NO_DEVICE; }
    hr = devs[index]->ActivateObject(IID_PPV_ARGS(src));
    free_devices(devs, n);
    return FAILED(hr) ? hr_to_err(hr) : WEBCAM_OK;
}

WebcamCapabilities* webcam_internal_query_capabilities(int device_index, int extended) {
    ComScope com;
    if (FAILED(MFStartup(MF_VERSION))) { webcam_internal_set_error(WEBCAM_ERR_IO); return NULL; }

    IMFMediaSource  *src = NULL;
    IMFSourceReader *reader = NULL;
    WebcamCapabilities *caps = NULL;
    WebcamFormatInfo *fmts = NULL;
    int count = 0, cap = 0, rc = activate_device(device_index, &src);

    if (rc == WEBCAM_OK) {
        IMFAttributes *attr = NULL;
        MFCreateAttributes(&attr, 1);
        if (attr) attr->SetUINT32(MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, TRUE);
        HRESULT hr = MFCreateSourceReaderFromMediaSource(src, attr, &reader);
        SafeRelease(&attr);
        if (FAILED(hr)) rc = hr_to_err(hr);
    }

    if (rc == WEBCAM_OK) {
        caps = (WebcamCapabilities*)calloc(1, sizeof *caps);
        if (!caps) rc = WEBCAM_ERR_NOMEM;
    }
    if (rc == WEBCAM_OK) {
        caps->min_width = caps->min_height = INT_MAX;
        for (DWORD i = 0; ; i++) {
            IMFMediaType *t = NULL;
            if (FAILED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &t))) break;

            GUID sub; UINT32 w = 0, h = 0; WebcamPixelFormat f;
            if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &sub)) && guid_to_fmt(sub, &f) &&
                (extended || f <= WEBCAM_FMT_MJPEG) &&     /* API original: formatos 0..4 */
                SUCCEEDED(MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h))) {
                int fps = ratio_to_fps(t);
                bool dup = false;
                for (int k = 0; k < count && !dup; k++)
                    dup = fmts[k].format == f && fmts[k].width == (int)w &&
                          fmts[k].height == (int)h && fmts[k].fps == fps;
                if (!dup) {
                    if (count == cap) {
                        int nc = cap ? cap * 2 : 32;
                        WebcamFormatInfo *nf = (WebcamFormatInfo*)realloc(fmts, (size_t)nc * sizeof *fmts);
                        if (!nf) { SafeRelease(&t); rc = WEBCAM_ERR_NOMEM; break; }
                        fmts = nf; cap = nc;
                    }
                    fmts[count].format = f; fmts[count].width = (int)w;
                    fmts[count].height = (int)h; fmts[count].fps = fps;
                    count++;
                    if ((int)w > caps->max_width)  caps->max_width  = (int)w;
                    if ((int)h > caps->max_height) caps->max_height = (int)h;
                    if ((int)w < caps->min_width)  caps->min_width  = (int)w;
                    if ((int)h < caps->min_height) caps->min_height = (int)h;
                }
            }
            SafeRelease(&t);
        }
        if (rc == WEBCAM_OK && count == 0) rc = WEBCAM_ERR_FORMAT;
    }

    SafeRelease(&reader);
    SafeRelease(&src);
    MFShutdown();

    if (rc != WEBCAM_OK) {
        free(fmts); free(caps);
        webcam_internal_set_error(rc);
        return NULL;
    }
    caps->formats = fmts;
    caps->format_count = count;
    return caps;
}

/* ── Negociacion de formato ────────────────────────────────────────────── */

/* Intenta fijar el tipo de salida `cand` a (w,h). Orden: tipo nativo exacto (mayor fps),
 * tipo sintetizado (requiere video processing del reader), tipo nativo mas cercano. */
static bool set_output_type(IMFSourceReader *r, WebcamPixelFormat cand, int w, int h) {
    GUID sub;
    if (!fmt_to_guid(cand, &sub)) return false;

    IMFMediaType *exact = NULL, *closest = NULL;
    int exact_fps = -1, closest_dist = INT_MAX;

    for (DWORD i = 0; ; i++) {
        IMFMediaType *t = NULL;
        if (FAILED(r->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &t))) break;
        GUID s; UINT32 tw = 0, th = 0;
        bool used = false;
        if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &s)) && IsEqualGUID(s, sub) &&
            SUCCEEDED(MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &tw, &th))) {
            if ((int)tw == w && (int)th == h) {
                int fps = ratio_to_fps(t);
                if (fps > exact_fps) { SafeRelease(&exact); exact = t; exact_fps = fps; used = true; }
            } else {
                int d = abs((int)tw - w) + abs((int)th - h);
                if (d < closest_dist) { SafeRelease(&closest); closest = t; closest_dist = d; used = true; }
            }
        }
        if (!used) SafeRelease(&t);
    }

    bool ok = false;
    if (exact) ok = SUCCEEDED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, exact));

    if (!ok) {
        IMFMediaType *t = NULL;
        if (SUCCEEDED(MFCreateMediaType(&t))) {
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            t->SetGUID(MF_MT_SUBTYPE, sub);
            MFSetAttributeSize(t, MF_MT_FRAME_SIZE, (UINT32)w, (UINT32)h);
            if (webcam_internal_is_rgb_family(cand)) {
                /* Pedir filas top-down (stride positivo) al convertidor */
                t->SetUINT32(MF_MT_DEFAULT_STRIDE, (UINT32)(w * webcam_internal_bpp(cand)));
                ok = SUCCEEDED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, t));
                if (!ok) t->DeleteItem(MF_MT_DEFAULT_STRIDE);
            }
            if (!ok) ok = SUCCEEDED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, t));
            SafeRelease(&t);
        }
    }
    if (!ok && closest)
        ok = SUCCEEDED(r->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, closest));

    SafeRelease(&exact);
    SafeRelease(&closest);
    return ok;
}

static int negotiate_format(Webcam *cam, IMFSourceReader *r) {
    WebcamPixelFormat cand[8];
    int n = 0;
    WebcamPixelFormat want = cam->req_format;
    bool want_rgb = webcam_internal_is_rgb_family(want) != 0;
    GUID dummy;

    if (fmt_to_guid(want, &dummy)) cand[n++] = want;
    if (want_rgb) {
        /* MF convierte a BGR32 con su video processor; si no, origen YUV/MJPEG + software */
        WebcamPixelFormat fb[] = { WEBCAM_FMT_BGR32, WEBCAM_FMT_BGR24, WEBCAM_FMT_YUYV,
                                   WEBCAM_FMT_NV12, WEBCAM_FMT_MJPEG };
        for (size_t i = 0; i < sizeof fb / sizeof fb[0]; i++) {
            bool seen = false;
            for (int k = 0; k < n; k++) seen = seen || cand[k] == fb[i];
            if (seen) continue;
            if (fb[i] == WEBCAM_FMT_MJPEG && !webcam_internal_has_mjpeg()) continue;
            cand[n++] = fb[i];
        }
    }
    if (n == 0) return WEBCAM_ERR_FORMAT;

    bool done = false;
    for (int i = 0; i < n && !done; i++) {
        if (!set_output_type(r, cand[i], cam->req_width, cam->req_height)) continue;

        IMFMediaType *cur = NULL;
        if (FAILED(r->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur))) continue;

        GUID sub; UINT32 w = 0, h = 0; WebcamPixelFormat got;
        bool good = SUCCEEDED(cur->GetGUID(MF_MT_SUBTYPE, &sub)) && guid_to_fmt(sub, &got) &&
                    SUCCEEDED(MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h));
        if (good) {
            INT32 stride = 0;
            UINT32 raw = 0;
            if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &raw))) stride = (INT32)raw;
            else if (FAILED(MFGetStrideForBitmapInfoHeader(sub.Data1, w, (LONG*)&stride))) stride = 0;
            if (stride == 0) stride = webcam_internal_min_stride(got, (int)w);

            cam->actual_width  = (int)w;
            cam->actual_height = (int)h;
            cam->native_format = got;
            cam->native_stride = stride;
            cam->soft_convert  = want_rgb && !same_layout(got, want);
            cam->conv_target   = soft_target(want);
            cam->format        = want_rgb ? want : got;
            done = true;
        }
        SafeRelease(&cur);
    }
    return done ? WEBCAM_OK : WEBCAM_ERR_FORMAT;
}

/* ── Apertura / cierre ─────────────────────────────────────────────────── */

static void release_frame_internal(Webcam *cam) {
    if (cam->locked) {
        if (cam->current_2d) cam->current_2d->Unlock2D();
        else if (cam->current_buffer) cam->current_buffer->Unlock();
        cam->locked = false;
    }
    SafeRelease(&cam->current_2d);
    SafeRelease(&cam->current_buffer);
    SafeRelease(&cam->current_sample);
}

static void cam_stop(Webcam *cam) {
    release_frame_internal(cam);
    cam->last_stride = 0;
    SafeRelease(&cam->procAmp);
    SafeRelease(&cam->camControl);
    SafeRelease(&cam->reader);
    free(cam->conv);
    cam->conv = NULL; cam->conv_size = 0;
    if (cam->mf_started) { MFShutdown(); cam->mf_started = false; }
}

static int cam_start(Webcam *cam) {
    ComScope com;
    if (FAILED(MFStartup(MF_VERSION))) return WEBCAM_ERR_IO;
    cam->mf_started = true;

    IMFMediaSource *src = NULL;
    IMFAttributes  *attr = NULL;
    int rc = activate_device(cam->device_index, &src);

    if (rc == WEBCAM_OK) {
        HRESULT hr = MFCreateAttributes(&attr, 2);
        if (SUCCEEDED(hr)) {
            /* Permite conversion de color (YUY2/NV12/MJPG -> RGB32) dentro del reader */
            attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            /* Libera la camara al soltar el reader */
            attr->SetUINT32(MF_SOURCE_READER_DISCONNECT_MEDIASOURCE_ON_SHUTDOWN, TRUE);
            hr = MFCreateSourceReaderFromMediaSource(src, attr, &cam->reader);
        }
        if (FAILED(hr)) rc = hr_to_err(hr);
    }
    if (rc == WEBCAM_OK) {
        cam->reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        cam->reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
        rc = negotiate_format(cam, cam->reader);
    }
    if (rc == WEBCAM_OK && cam->soft_convert) {
        cam->conv_size = webcam_convert_size(cam->actual_width, cam->actual_height, cam->conv_target);
        cam->conv = (unsigned char*)malloc(cam->conv_size);
        if (!cam->conv) rc = WEBCAM_ERR_NOMEM;
    }
    if (rc == WEBCAM_OK) {
        src->QueryInterface(IID_PPV_ARGS(&cam->procAmp));      /* pueden no existir */
        src->QueryInterface(IID_PPV_ARGS(&cam->camControl));
    }

    SafeRelease(&attr);
    SafeRelease(&src);
    if (rc != WEBCAM_OK) cam_stop(cam);
    return rc;
}

WEBCAM_API Webcam* webcam_open(int width, int height, int device_index, WebcamPixelFormat format) {
    if (width <= 0 || height <= 0 || device_index < 0) {
        webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
        return NULL;
    }
    Webcam *cam = (Webcam*)calloc(1, sizeof *cam);
    if (!cam) { webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }

    cam->device_index = device_index;
    cam->req_width = width; cam->req_height = height; cam->req_format = format;
    cam->timeout_ms = WEBCAM_DEFAULT_TIMEOUT_MS;

    int rc = cam_start(cam);
    if (rc != WEBCAM_OK) { free(cam); webcam_internal_set_error(rc); return NULL; }
    webcam_internal_set_error(WEBCAM_OK);
    return cam;
}

WEBCAM_API int webcam_reopen(Webcam *cam) {
    if (!cam) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    ComScope com;     /* mantiene COM vivo mientras se liberan los objetos */
    cam_stop(cam);
    int rc = cam_start(cam);
    return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
}

WEBCAM_API void webcam_close(Webcam *cam) {
    if (!cam) return;
    ComScope com;
    cam_stop(cam);
    free(cam);
}

WEBCAM_API int webcam_set_timeout(Webcam *cam, int timeout_ms) {
    if (!cam || timeout_ms < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    cam->timeout_ms = timeout_ms;
    return WEBCAM_OK;
}

/* ── Captura ───────────────────────────────────────────────────────────── */

WEBCAM_API void webcam_release_frame(Webcam *cam) {
    if (cam) release_frame_internal(cam);
}

WEBCAM_API int webcam_capture(Webcam *cam, WebcamFrame *frame) {
    if (!cam || !frame) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!cam->reader)   return webcam_internal_set_error(WEBCAM_ERR_DISCONNECTED);

    release_frame_internal(cam);   /* el frame anterior deja de ser valido */

    DWORD t0 = GetTickCount();
    int bad = 0;

    for (;;) {
        DWORD flags = 0;
        LONGLONG ts100ns = 0;
        IMFSample *sample = NULL;

        HRESULT hr = cam->reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL,
                                              &flags, &ts100ns, &sample);
        if (FAILED(hr))                                return webcam_internal_set_error(hr_to_err(hr));
        if (flags & MF_SOURCE_READERF_ERROR)           { SafeRelease(&sample); return webcam_internal_set_error(WEBCAM_ERR_IO); }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)     { SafeRelease(&sample); return webcam_internal_set_error(WEBCAM_ERR_DISCONNECTED); }

        if (!sample) {   /* STREAMTICK / hueco: reintentar hasta agotar el timeout */
            if ((int)(GetTickCount() - t0) >= cam->timeout_ms) return webcam_internal_set_error(WEBCAM_ERR_TIMEOUT);
            continue;
        }

        DWORD nbuf = 0;
        IMFMediaBuffer *buf = NULL;
        sample->GetBufferCount(&nbuf);
        if (nbuf == 1) sample->GetBufferByIndex(0, &buf);
        else           sample->ConvertToContiguousBuffer(&buf);
        if (!buf) { sample->Release(); return webcam_internal_set_error(WEBCAM_ERR_IO); }

        /* Lock2D informa el pitch real. `data` se entrega SIEMPRE como la primera fila en
         * memoria (igual que la libreria original); un pitch negativo marca imagen bottom-up. */
        IMF2DBuffer *b2 = NULL;
        BYTE *data = NULL; LONG pitch = 0; DWORD len = 0;
        bool locked = false;
        buf->QueryInterface(IID_PPV_ARGS(&b2));
        if (b2 && SUCCEEDED(b2->Lock2D(&data, &pitch))) {
            locked = true;
            if (pitch < 0 && webcam_internal_bpp(cam->native_format))
                data = data + (ptrdiff_t)pitch * (ptrdiff_t)(cam->actual_height - 1);   /* -> menor direccion */
        } else {
            SafeRelease(&b2);
            BYTE *p = NULL;
            if (SUCCEEDED(buf->Lock(&p, NULL, NULL))) {
                locked = true;
                pitch = cam->native_stride;
                data = p;
            }
        }
        buf->GetCurrentLength(&len);

        if (!locked) { SafeRelease(&b2); buf->Release(); sample->Release(); return webcam_internal_set_error(WEBCAM_ERR_IO); }

        size_t expected = webcam_internal_frame_size(cam->native_format, cam->actual_width,
                                                      cam->actual_height, abs((int)pitch));
        bool corrupt = (cam->native_format != WEBCAM_FMT_MJPEG && len < expected) ||
                       (cam->native_format == WEBCAM_FMT_MJPEG && len == 0);
        if (corrupt) {
            if (b2) b2->Unlock2D(); else buf->Unlock();
            SafeRelease(&b2); buf->Release(); sample->Release();
            if (++bad >= MAX_BAD_FRAMES) return webcam_internal_set_error(WEBCAM_ERR_IO);
            continue;
        }

        uint64_t ts = ts100ns > 0 ? (uint64_t)(ts100ns / 10000) : (uint64_t)GetTickCount64();

        if (cam->soft_convert) {
            WebcamSrc in = { data, cam->actual_width, cam->actual_height, (int)len,
                             cam->native_format, (int)pitch };
            int rc = webcam_internal_convert(&in, cam->conv_target, cam->conv, cam->conv_size);

            if (b2) b2->Unlock2D(); else buf->Unlock();   /* ya copiado: liberar ahora */
            SafeRelease(&b2); buf->Release(); sample->Release();
            if (rc != WEBCAM_OK) {
                if (++bad >= MAX_BAD_FRAMES) return webcam_internal_set_error(rc);
                continue;
            }
            frame->data    = cam->conv;
            frame->size    = (int)cam->conv_size;
            cam->last_stride = cam->actual_width * webcam_internal_bpp(cam->conv_target);
        } else {
            cam->current_sample = sample;
            cam->current_buffer = buf;
            cam->current_2d     = b2;
            cam->locked         = true;
            frame->data    = data;                   /* ZERO-COPY hasta release_frame */
            frame->size    = (int)len;
            cam->last_stride = (int)pitch;
        }
        frame->width        = cam->actual_width;
        frame->height       = cam->actual_height;
        frame->format       = cam->format;
        frame->timestamp_ms = ts;
        return WEBCAM_OK;
    }
}

/* ── Informacion ───────────────────────────────────────────────────────── */

WEBCAM_API int webcam_get_stride(Webcam *cam) {
    return cam ? (cam->last_stride ? cam->last_stride : cam->native_stride) : 0;
}
WEBCAM_API int webcam_get_actual_width(Webcam *cam)  { return cam ? cam->actual_width  : 0; }
WEBCAM_API int webcam_get_actual_height(Webcam *cam) { return cam ? cam->actual_height : 0; }
WEBCAM_API WebcamPixelFormat webcam_get_format(Webcam *cam) {
    return cam ? cam->format : WEBCAM_FMT_YUYV;
}

/* ── Controles ─────────────────────────────────────────────────────────── */
/* Nota: las unidades son las de DirectShow (p. ej. exposicion en log2 segundos), distintas
 * de V4L2. Para codigo portable usar webcam_get/set_parameter_normalized. */

struct PMap { bool camctl; long prop; };

static bool pmap(WebcamParameter p, PMap *m) {
    switch (p) {
        case WEBCAM_PARAM_BRIGHTNESS:    *m = { false, VideoProcAmp_Brightness };   return true;
        case WEBCAM_PARAM_CONTRAST:      *m = { false, VideoProcAmp_Contrast };     return true;
        case WEBCAM_PARAM_SATURATION:    *m = { false, VideoProcAmp_Saturation };   return true;
        case WEBCAM_PARAM_SHARPNESS:     *m = { false, VideoProcAmp_Sharpness };    return true;
        case WEBCAM_PARAM_GAIN:          *m = { false, VideoProcAmp_Gain };         return true;
        case WEBCAM_PARAM_WHITE_BALANCE: *m = { false, VideoProcAmp_WhiteBalance }; return true;
        case WEBCAM_PARAM_EXPOSURE:      *m = { true,  CameraControl_Exposure };    return true;
        case WEBCAM_PARAM_FOCUS:         *m = { true,  CameraControl_Focus };       return true;
        case WEBCAM_PARAM_ZOOM:          *m = { true,  CameraControl_Zoom };        return true;
        default: return false;
    }
}

static int get_range(Webcam *c, const PMap &m, WebcamParamRange *r) {
    long mn = 0, mx = 0, st = 1, df = 0, caps = 0;
    HRESULT hr;
    if (m.camctl) { if (!c->camControl) return WEBCAM_ERR_UNSUPPORTED; hr = c->camControl->GetRange(m.prop, &mn, &mx, &st, &df, &caps); }
    else          { if (!c->procAmp)    return WEBCAM_ERR_UNSUPPORTED; hr = c->procAmp->GetRange(m.prop, &mn, &mx, &st, &df, &caps); }
    if (FAILED(hr)) return WEBCAM_ERR_UNSUPPORTED;
    r->min = mn; r->max = mx; r->step = st > 0 ? st : 1; r->def = df;
    r->has_auto = (caps & 1) ? 1 : 0;   /* *_Flags_Auto == 1 */
    return WEBCAM_OK;
}

static HRESULT ctl_get(Webcam *c, const PMap &m, long *v, long *flags) {
    if (m.camctl) return c->camControl ? c->camControl->Get(m.prop, v, flags) : E_NOINTERFACE;
    return c->procAmp ? c->procAmp->Get(m.prop, v, flags) : E_NOINTERFACE;
}

static HRESULT ctl_set(Webcam *c, const PMap &m, long v, bool is_auto) {
    if (m.camctl) {
        if (!c->camControl) return E_NOINTERFACE;
        return c->camControl->Set(m.prop, v, is_auto ? CameraControl_Flags_Auto : CameraControl_Flags_Manual);
    }
    if (!c->procAmp) return E_NOINTERFACE;
    return c->procAmp->Set(m.prop, v, is_auto ? VideoProcAmp_Flags_Auto : VideoProcAmp_Flags_Manual);
}

WEBCAM_API int webcam_get_parameter_range(Webcam *cam, WebcamParameter param, WebcamParamRange *range) {
    PMap m;
    if (!cam || !range) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!pmap(param, &m)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    int rc = get_range(cam, m, range);
    return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
}

WEBCAM_API int webcam_get_parameter_ex(Webcam *cam, WebcamParameter param, long *value) {
    PMap m; long v = 0, f = 0;
    if (!cam || !value) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!pmap(param, &m)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    if (FAILED(ctl_get(cam, m, &v, &f))) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    *value = v;
    return WEBCAM_OK;
}

WEBCAM_API long webcam_get_parameter(Webcam *cam, WebcamParameter param) {
    long v = 0;
    return webcam_get_parameter_ex(cam, param, &v) == WEBCAM_OK ? v : -1;
}

WEBCAM_API int webcam_set_parameter(Webcam *cam, WebcamParameter param, long value) {
    PMap m;
    if (!cam) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!pmap(param, &m)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    return SUCCEEDED(ctl_set(cam, m, value, false)) ? WEBCAM_OK
                                                    : webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
}

WEBCAM_API int webcam_set_auto(Webcam *cam, WebcamParameter param, int is_auto) {
    PMap m; long v = 0, f = 0;
    if (!cam) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!pmap(param, &m)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);

    /* Conservar el valor actual al cambiar de modo (antes se forzaba 0 al pasar a manual) */
    if (FAILED(ctl_get(cam, m, &v, &f))) {
        WebcamParamRange r;
        v = (get_range(cam, m, &r) == WEBCAM_OK) ? r.def : 0;
    }
    return SUCCEEDED(ctl_set(cam, m, v, is_auto != 0)) ? WEBCAM_OK
                                                        : webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
}

} /* extern "C" */

#endif /* _WIN32 */
