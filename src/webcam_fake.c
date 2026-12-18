// ============================================================================
// webcam_fake.c - Backend simulado para pruebas automaticas (sin hardware)
//
// Genera un patron de 4 cuadrantes (rojo, verde / azul, blanco) en YUYV, NV12 o
// YUV420 y reproduce la logica de negociacion/conversion de los backends reales.
// ============================================================================
#ifdef WEBCAM_BACKEND_FAKE

#include "webcam_internal.h"
#include "webcam_fake.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { WebcamPixelFormat f; int w, h, fps; } FakeMode;

static const FakeMode k_modes[] = {
    { WEBCAM_FMT_YUYV,   640,  480, 30 },
    { WEBCAM_FMT_YUYV,  1280,  720, 15 },
    { WEBCAM_FMT_NV12,   640,  480, 30 },
    { WEBCAM_FMT_YUV420, 640,  480, 30 },
};
#define N_MODES ((int)(sizeof k_modes / sizeof k_modes[0]))
#define N_DEVICES 2
#define N_PARAMS 10

typedef struct { long min, max, step, def; int has_auto; } FakeRange;
static const FakeRange k_ranges[N_PARAMS] = {
    [WEBCAM_PARAM_BRIGHTNESS]    = {   0,  255,  1, 128, 0 },
    [WEBCAM_PARAM_CONTRAST]      = {   0,  255,  1, 128, 0 },
    [WEBCAM_PARAM_SATURATION]    = {   0,  255,  1, 128, 0 },
    [WEBCAM_PARAM_EXPOSURE]      = {   3, 2047,  1, 250, 1 },
    [WEBCAM_PARAM_FOCUS]         = {   0,  250,  5,   0, 1 },
    [WEBCAM_PARAM_ZOOM]          = { 100,  500,  1, 100, 0 },
    [WEBCAM_PARAM_GAIN]          = {   0,  100,  1,  50, 1 },
    [WEBCAM_PARAM_SHARPNESS]     = {   0,    6,  1,   3, 0 },
    [WEBCAM_PARAM_WHITE_BALANCE] = { 2800, 6500, 10, 4600, 1 },
};

struct Webcam {
    int index, req_w, req_h;
    WebcamPixelFormat req_format;
    int w, h, stride, last_stride;
    WebcamPixelFormat format, native;
    int soft;
    unsigned char *native_buf; size_t native_size;
    unsigned char *conv;       size_t conv_size;
    uint64_t clock_ms;
    int timeout_ms, disconnected;
    long value[N_PARAMS];
    int  is_auto[N_PARAMS];
};

WEBCAM_API void webcam_fake_set_disconnected(Webcam *cam, int d) { if (cam) cam->disconnected = d; }

/* ── Enumeracion y capacidades ─────────────────────────────────────────── */
WEBCAM_API WebcamInfo* webcam_list_devices(int *count) {
    if (!count) { webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG); return NULL; }
    WebcamInfo *l = (WebcamInfo*)calloc(N_DEVICES, sizeof *l);
    if (!l) { *count = 0; return NULL; }
    for (int i = 0; i < N_DEVICES; i++) {
        l[i].index = i;
        snprintf(l[i].name, sizeof l[i].name, "Fake Camera %d", i);
        snprintf(l[i].path, sizeof l[i].path, "fake://%d", i);
    }
    *count = N_DEVICES;
    return l;
}

WebcamCapabilities* webcam_internal_query_capabilities(int idx, int extended) {
    if (idx < 0 || idx >= N_DEVICES) { webcam_internal_set_error(WEBCAM_ERR_NO_DEVICE); return NULL; }
    WebcamCapabilities *c = (WebcamCapabilities*)calloc(1, sizeof *c);
    WebcamFormatInfo *f = (WebcamFormatInfo*)malloc(sizeof(WebcamFormatInfo) * N_MODES);
    if (!c || !f) { free(c); free(f); return NULL; }
    c->min_width = c->min_height = 0x7FFFFFFF;
    int n = 0;
    for (int i = 0; i < N_MODES; i++) {
        if (!extended && k_modes[i].f > WEBCAM_FMT_MJPEG) continue;   /* API original: formatos 0..4 */
        f[n].format = k_modes[i].f; f[n].width = k_modes[i].w;
        f[n].height = k_modes[i].h; f[n].fps = k_modes[i].fps; n++;
        if (k_modes[i].w > c->max_width)  c->max_width  = k_modes[i].w;
        if (k_modes[i].h > c->max_height) c->max_height = k_modes[i].h;
        if (k_modes[i].w < c->min_width)  c->min_width  = k_modes[i].w;
        if (k_modes[i].h < c->min_height) c->min_height = k_modes[i].h;
    }
    c->formats = f; c->format_count = n;
    return c;
}

/* ── Generacion del patron ─────────────────────────────────────────────── */
/* Y,U,V (BT.601 limitado) de rojo, verde, azul, blanco */
static const unsigned char k_yuv[4][3] = { {82,90,240}, {145,54,34}, {41,240,110}, {235,128,128} };

static void fill_pattern(Webcam *c) {
    int w = c->w, h = c->h;
    unsigned char *b = c->native_buf;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const unsigned char *p = k_yuv[(x >= w / 2) + 2 * (y >= h / 2)];
            if (c->native == WEBCAM_FMT_YUYV) {
                unsigned char *d = b + (size_t)y * c->stride + (size_t)(x & ~1) * 2;
                d[(x & 1) * 2] = p[0]; d[1] = p[1]; d[3] = p[2];
            } else {
                b[(size_t)y * c->stride + x] = p[0];
                if (!(x & 1) && !(y & 1)) {
                    size_t cy = (size_t)(y / 2), cx = (size_t)(x / 2);
                    unsigned char *uv = b + (size_t)c->stride * h;
                    if (c->native == WEBCAM_FMT_NV12) {
                        uv[cy * c->stride + 2 * cx] = p[1]; uv[cy * c->stride + 2 * cx + 1] = p[2];
                    } else {
                        size_t cs = (size_t)c->stride / 2;
                        unsigned char *vp = uv + cs * (size_t)(h / 2);
                        uv[cy * cs + cx] = p[1]; vp[cy * cs + cx] = p[2];
                    }
                }
            }
        }
    }
}

/* ── Ciclo de vida ─────────────────────────────────────────────────────── */
static void free_buffers(Webcam *c) {
    free(c->native_buf); free(c->conv);
    c->native_buf = c->conv = NULL;
}

static int cam_start(Webcam *c) {
    int rgb = webcam_internal_is_rgb_family(c->req_format);
    WebcamPixelFormat want = rgb ? WEBCAM_FMT_YUYV : c->req_format;

    /* modo mas cercano en el formato pedido (como hace un driver real) */
    int best = -1, bd = 0;
    for (int i = 0; i < N_MODES; i++) {
        if (k_modes[i].f != want) continue;
        int d = abs(k_modes[i].w - c->req_w) + abs(k_modes[i].h - c->req_h);
        if (best < 0 || d < bd) { best = i; bd = d; }
    }
    if (best < 0) return WEBCAM_ERR_FORMAT;

    c->w = k_modes[best].w; c->h = k_modes[best].h;
    c->native = want;
    c->stride = webcam_internal_min_stride(want, c->w);
    c->soft = rgb;
    c->format = rgb ? c->req_format : want;

    c->native_size = webcam_internal_frame_size(want, c->w, c->h, c->stride);
    c->native_buf = (unsigned char*)calloc(1, c->native_size);
    if (!c->native_buf) return WEBCAM_ERR_NOMEM;
    fill_pattern(c);

    if (c->soft) {
        c->conv_size = webcam_convert_size(c->w, c->h, c->format);
        c->conv = (unsigned char*)malloc(c->conv_size);
        if (!c->conv) { free_buffers(c); return WEBCAM_ERR_NOMEM; }
    }
    c->disconnected = 0;
    c->last_stride = 0;
    return WEBCAM_OK;
}

WEBCAM_API Webcam* webcam_open(int w, int h, int idx, WebcamPixelFormat f) {
    if (w <= 0 || h <= 0 || idx < 0) { webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG); return NULL; }
    if (idx >= N_DEVICES)            { webcam_internal_set_error(WEBCAM_ERR_NO_DEVICE);   return NULL; }
    Webcam *c = (Webcam*)calloc(1, sizeof *c);
    if (!c) { webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }
    c->index = idx; c->req_w = w; c->req_h = h; c->req_format = f;
    c->timeout_ms = WEBCAM_DEFAULT_TIMEOUT_MS;
    for (int p = 1; p < N_PARAMS; p++) { c->value[p] = k_ranges[p].def; c->is_auto[p] = k_ranges[p].has_auto; }
    int rc = cam_start(c);
    if (rc != WEBCAM_OK) { free(c); webcam_internal_set_error(rc); return NULL; }
    webcam_internal_set_error(WEBCAM_OK);
    return c;
}

WEBCAM_API int webcam_reopen(Webcam *c) {
    if (!c) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    free_buffers(c);
    int rc = cam_start(c);
    return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
}

WEBCAM_API void webcam_close(Webcam *c) { if (c) { free_buffers(c); free(c); } }
WEBCAM_API void webcam_release_frame(Webcam *c) { (void)c; }

WEBCAM_API int webcam_set_timeout(Webcam *c, int ms) {
    if (!c || ms < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    c->timeout_ms = ms; return WEBCAM_OK;
}

WEBCAM_API int webcam_capture(Webcam *c, WebcamFrame *fr) {
    if (!c || !fr) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (c->disconnected) return webcam_internal_set_error(WEBCAM_ERR_DISCONNECTED);

    c->clock_ms += 33;
    fr->width = c->w; fr->height = c->h; fr->format = c->format; fr->timestamp_ms = c->clock_ms;
    if (c->soft) {
        WebcamSrc in = { c->native_buf, c->w, c->h, (int)c->native_size, c->native, c->stride };
        int rc = webcam_internal_convert(&in, c->format, c->conv, c->conv_size);
        if (rc != WEBCAM_OK) return webcam_internal_set_error(rc);
        fr->data = c->conv; fr->size = (int)c->conv_size;
        c->last_stride = c->w * webcam_internal_bpp(c->format);
    } else {
        fr->data = c->native_buf; fr->size = (int)c->native_size; c->last_stride = c->stride;
    }
    return WEBCAM_OK;
}

WEBCAM_API int webcam_get_stride(Webcam *c) { return c ? (c->last_stride ? c->last_stride : c->stride) : 0; }
WEBCAM_API int webcam_get_actual_width(Webcam *c)  { return c ? c->w : 0; }
WEBCAM_API int webcam_get_actual_height(Webcam *c) { return c ? c->h : 0; }
WEBCAM_API WebcamPixelFormat webcam_get_format(Webcam *c) { return c ? c->format : WEBCAM_FMT_YUYV; }

/* ── Controles ─────────────────────────────────────────────────────────── */
static int valid_param(Webcam *c, WebcamParameter p) {
    return c && p >= WEBCAM_PARAM_BRIGHTNESS && p <= WEBCAM_PARAM_WHITE_BALANCE;
}

WEBCAM_API int webcam_get_parameter_range(Webcam *c, WebcamParameter p, WebcamParamRange *r) {
    if (!r || !valid_param(c, p)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    r->min = k_ranges[p].min; r->max = k_ranges[p].max; r->step = k_ranges[p].step;
    r->def = k_ranges[p].def; r->has_auto = k_ranges[p].has_auto;
    return WEBCAM_OK;
}

WEBCAM_API int webcam_get_parameter_ex(Webcam *c, WebcamParameter p, long *v) {
    if (!v || !valid_param(c, p)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    *v = c->value[p]; return WEBCAM_OK;
}

WEBCAM_API long webcam_get_parameter(Webcam *c, WebcamParameter p) {
    long v = 0; return webcam_get_parameter_ex(c, p, &v) == WEBCAM_OK ? v : -1;
}

WEBCAM_API int webcam_set_auto(Webcam *c, WebcamParameter p, int a) {
    if (!valid_param(c, p) || !k_ranges[p].has_auto) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    c->is_auto[p] = a ? 1 : 0; return WEBCAM_OK;
}

WEBCAM_API int webcam_set_parameter(Webcam *c, WebcamParameter p, long v) {
    if (!valid_param(c, p)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    if (v < k_ranges[p].min || v > k_ranges[p].max) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    c->value[p] = v; c->is_auto[p] = 0; return WEBCAM_OK;
}

#endif /* WEBCAM_BACKEND_FAKE */
