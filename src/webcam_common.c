// ============================================================================
// webcam_common.c - Codigo independiente de la plataforma
// ============================================================================
#include "webcam_internal.h"
#include <stdlib.h>
#include <string.h>

#ifndef WEBCAM_VERSION_STRING
#define WEBCAM_VERSION_STRING "2.0.0"
#endif

/* ── Ultimo error por hilo ─────────────────────────────────────────────── */
#if defined(_MSC_VER)
  #define WEBCAM_TLS __declspec(thread)
#elif defined(__GNUC__) || defined(__clang__)
  #define WEBCAM_TLS __thread
#else
  #define WEBCAM_TLS _Thread_local
#endif

static WEBCAM_TLS int g_last_error = 0;

int webcam_internal_set_error(int err) {
    g_last_error = err;
    return err;
}

WEBCAM_API int webcam_last_error(void) { return g_last_error; }

WEBCAM_API const char* webcam_strerror(int err) {
    switch (err) {
        case WEBCAM_OK:               return "OK";
        case WEBCAM_ERR_GENERIC:      return "Error generico";
        case WEBCAM_ERR_TIMEOUT:      return "Tiempo de espera agotado";
        case WEBCAM_ERR_INVALID_ARG:  return "Argumento invalido";
        case WEBCAM_ERR_NO_DEVICE:    return "Dispositivo inexistente o inaccesible";
        case WEBCAM_ERR_DISCONNECTED: return "Camara desconectada";
        case WEBCAM_ERR_UNSUPPORTED:  return "Funcion o control no soportado";
        case WEBCAM_ERR_BUSY:         return "Dispositivo en uso";
        case WEBCAM_ERR_FORMAT:       return "No se pudo negociar un formato utilizable";
        case WEBCAM_ERR_NOMEM:        return "Sin memoria";
        case WEBCAM_ERR_IO:           return "Error de entrada/salida";
        case WEBCAM_ERR_PERMISSION:   return "Permiso de camara denegado";
        default:                      return "Error desconocido";
    }
}

WEBCAM_API const char* webcam_version_string(void) { return WEBCAM_VERSION_STRING; }
WEBCAM_API int         webcam_api_version(void)    { return WEBCAM_API_VERSION; }

/* ── Liberacion ────────────────────────────────────────────────────────── */
WEBCAM_API void webcam_free_list(WebcamInfo *list) {
    free(list);
}

WEBCAM_API void webcam_free_capabilities(WebcamCapabilities *caps) {
    if (caps) {
        free(caps->formats);
        free(caps);
    }
}

/* ── Tamanos de formato ────────────────────────────────────────────────── */
int webcam_internal_bpp(WebcamPixelFormat f) {
    switch (f) {
        case WEBCAM_FMT_RGB24: case WEBCAM_FMT_BGR24: return 3;
        case WEBCAM_FMT_RGB32: case WEBCAM_FMT_BGR32: return 4;
        case WEBCAM_FMT_YUYV: case WEBCAM_FMT_UYVY:    return 2;
        default:                                       return 0;
    }
}

int webcam_internal_is_rgb_family(WebcamPixelFormat f) {
    return f == WEBCAM_FMT_RGB24 || f == WEBCAM_FMT_RGB32 ||
           f == WEBCAM_FMT_BGR24 || f == WEBCAM_FMT_BGR32;
}

int webcam_internal_min_stride(WebcamPixelFormat f, int width) {
    int bpp = webcam_internal_bpp(f);
    return bpp ? width * bpp : width;   /* planares: stride del plano Y */
}

size_t webcam_internal_frame_size(WebcamPixelFormat f, int width, int height, int stride) {
    size_t s = (size_t)(stride > 0 ? stride : webcam_internal_min_stride(f, width));
    switch (f) {
        case WEBCAM_FMT_YUV420:
        case WEBCAM_FMT_NV12:   return s * (size_t)height * 3 / 2;
        case WEBCAM_FMT_MJPEG:  return 0;
        default:                return s * (size_t)height;
    }
}

/* ── API heredada de la v1 ─────────────────────────────────────────────── */
WEBCAM_API size_t webcam_calc_frame_size(WebcamPixelFormat format, int width, int height,
                                         size_t bytesused) {
    size_t pixels = (size_t)width * (size_t)height;
    switch (format) {
        case WEBCAM_FMT_RGB24: case WEBCAM_FMT_BGR24: return pixels * 3;
        case WEBCAM_FMT_RGB32: case WEBCAM_FMT_BGR32: return pixels * 4;
        case WEBCAM_FMT_YUYV: case WEBCAM_FMT_UYVY:    return pixels * 2;
        case WEBCAM_FMT_YUV420: case WEBCAM_FMT_NV12:  return pixels * 3 / 2;
        default:                                       return bytesused;   /* MJPEG */
    }
}

WEBCAM_API WebcamCapabilities* webcam_query_capabilities(int device_index) {
    return webcam_internal_query_capabilities(device_index, 0);
}

WEBCAM_API WebcamCapabilities* webcam_query_capabilities_ex(int device_index, int flags) {
    return webcam_internal_query_capabilities(device_index, (flags & WEBCAM_CAPS_EXTENDED) != 0);
}

/* ── Seleccion de formato ──────────────────────────────────────────────── */
WEBCAM_API WebcamFormatInfo* webcam_find_best_format(
    WebcamCapabilities *caps, int preferred_width, int preferred_height,
    WebcamPixelFormat preferred_format) {

    if (!caps || !caps->formats || caps->format_count <= 0) return NULL;

    WebcamFormatInfo *best = NULL;
    int b_match = 0, b_dist = 0, b_fps = 0;

    for (int i = 0; i < caps->format_count; i++) {
        WebcamFormatInfo *f = &caps->formats[i];
        int match = (f->format == preferred_format);
        int dist  = abs(f->width - preferred_width) + abs(f->height - preferred_height);
        /* Preferir >= 30 fps lo mas cercano a 30; si no hay, el mayor por debajo */
        int fpen  = (f->fps >= 30) ? (f->fps - 30) : (1000 + (30 - f->fps));

        int better;
        if (!best)                    better = 1;
        else if (match != b_match)    better = match > b_match;
        else if (dist  != b_dist)     better = dist  < b_dist;
        else                          better = fpen  < b_fps;

        if (better) { best = f; b_match = match; b_dist = dist; b_fps = fpen; }
    }
    return best;
}

/* ── Conversion de formatos ────────────────────────────────────────────── */
static inline unsigned char clamp8(int v) {
    return (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

/* BT.601, rango limitado */
static inline void yuv_to_rgb(int y, int u, int v, int *r, int *g, int *b) {
    int c = y - 16, d = u - 128, e = v - 128;
    if (c < 0) c = 0;
    *r = clamp8((298 * c + 409 * e + 128) >> 8);
    *g = clamp8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clamp8((298 * c + 516 * d + 128) >> 8);
}

static inline void put_px(unsigned char *d, WebcamPixelFormat o, int r, int g, int b) {
    switch (o) {
        case WEBCAM_FMT_RGB24: d[0] = (unsigned char)r; d[1] = (unsigned char)g; d[2] = (unsigned char)b; break;
        case WEBCAM_FMT_BGR24: d[0] = (unsigned char)b; d[1] = (unsigned char)g; d[2] = (unsigned char)r; break;
        case WEBCAM_FMT_RGB32: d[0] = (unsigned char)r; d[1] = (unsigned char)g; d[2] = (unsigned char)b; d[3] = 255; break;
        default:               d[0] = (unsigned char)b; d[1] = (unsigned char)g; d[2] = (unsigned char)r; d[3] = 255; break;
    }
}

/* Fila `y` (contada desde arriba) del primer plano, segun el signo del stride. */
static inline const unsigned char* row_ptr(const WebcamSrc *s, int y) {
    if (s->stride < 0) return s->data + (size_t)(s->height - 1 - y) * (size_t)(-s->stride);
    return s->data + (size_t)y * (size_t)s->stride;
}

WEBCAM_API size_t webcam_convert_size(int width, int height, WebcamPixelFormat out) {
    if (width <= 0 || height <= 0 || !webcam_internal_is_rgb_family(out)) return 0;
    return (size_t)width * (size_t)height * (size_t)webcam_internal_bpp(out);
}

static void convert_packed_rgb(const WebcamSrc *src, WebcamPixelFormat out, unsigned char *dst) {
    int w = src->width, h = src->height;
    int sbpp = webcam_internal_bpp(src->format);
    int obpp = webcam_internal_bpp(out);

    for (int y = 0; y < h; y++) {
        const unsigned char *s = row_ptr(src, y);
        unsigned char *d = dst + (size_t)y * (size_t)w * (size_t)obpp;

        if (src->format == out) { memcpy(d, s, (size_t)w * (size_t)obpp); continue; }

        for (int x = 0; x < w; x++, s += sbpp, d += obpp) {
            int r, g, b;
            if (src->format == WEBCAM_FMT_RGB24 || src->format == WEBCAM_FMT_RGB32) {
                r = s[0]; g = s[1]; b = s[2];
            } else {
                b = s[0]; g = s[1]; r = s[2];
            }
            put_px(d, out, r, g, b);
        }
    }
}

static void convert_yuyv(const WebcamSrc *src, WebcamPixelFormat out, unsigned char *dst) {
    int w = src->width, h = src->height, obpp = webcam_internal_bpp(out);
    int uyvy = (src->format == WEBCAM_FMT_UYVY);
    for (int y = 0; y < h; y++) {
        const unsigned char *s = row_ptr(src, y);
        unsigned char *d = dst + (size_t)y * (size_t)w * (size_t)obpp;
        for (int x = 0; x + 1 < w; x += 2, s += 4, d += 2 * obpp) {
            int r, g, b;
            int y0 = uyvy ? s[1] : s[0], u = uyvy ? s[0] : s[1];
            int y1 = uyvy ? s[3] : s[2], v = uyvy ? s[2] : s[3];
            yuv_to_rgb(y0, u, v, &r, &g, &b); put_px(d,        out, r, g, b);
            yuv_to_rgb(y1, u, v, &r, &g, &b); put_px(d + obpp, out, r, g, b);
        }
    }
}

static void convert_planar(const WebcamSrc *src, WebcamPixelFormat out, unsigned char *dst) {
    int w = src->width, h = src->height, obpp = webcam_internal_bpp(out);
    int ys = abs(src->stride);
    const unsigned char *yp = src->data;
    const unsigned char *up = src->data + (size_t)ys * (size_t)h;
    int cs, nv12 = (src->format == WEBCAM_FMT_NV12);
    const unsigned char *vp = NULL;

    if (nv12) cs = ys;
    else { cs = ys / 2; vp = up + (size_t)cs * (size_t)((h + 1) / 2); }

    for (int y = 0; y < h; y++) {
        unsigned char *d = dst + (size_t)y * (size_t)w * (size_t)obpp;
        for (int x = 0; x < w; x++, d += obpp) {
            int u, v, cy = y >> 1, cx = x >> 1;
            if (nv12) { u = up[(size_t)cy * cs + 2 * cx]; v = up[(size_t)cy * cs + 2 * cx + 1]; }
            else      { u = up[(size_t)cy * cs + cx];     v = vp[(size_t)cy * cs + cx]; }
            int r, g, b;
            yuv_to_rgb(yp[(size_t)y * ys + x], u, v, &r, &g, &b);
            put_px(d, out, r, g, b);
        }
    }
}

int webcam_internal_convert(const WebcamSrc *src, WebcamPixelFormat out,
                            unsigned char *dst, size_t dst_size) {
    if (!src || !src->data || !dst || src->width <= 0 || src->height <= 0)
        return WEBCAM_ERR_INVALID_ARG;
    if (!webcam_internal_is_rgb_family(out)) return WEBCAM_ERR_UNSUPPORTED;
    if (dst_size < webcam_convert_size(src->width, src->height, out))
        return WEBCAM_ERR_INVALID_ARG;

    /* Los formatos con submuestreo de croma exigen dimensiones pares */
    if ((src->format == WEBCAM_FMT_YUYV || src->format == WEBCAM_FMT_UYVY ||
         src->format == WEBCAM_FMT_YUV420 || src->format == WEBCAM_FMT_NV12) && ((src->width | src->height) & 1))
        return WEBCAM_ERR_FORMAT;

    WebcamSrc t = *src;
    if (t.stride == 0 && src->format != WEBCAM_FMT_MJPEG)
        t.stride = webcam_internal_min_stride(src->format, src->width);

    switch (src->format) {
        case WEBCAM_FMT_RGB24: case WEBCAM_FMT_RGB32:
        case WEBCAM_FMT_BGR24: case WEBCAM_FMT_BGR32:
            convert_packed_rgb(&t, out, dst);
            return WEBCAM_OK;

        case WEBCAM_FMT_YUYV:
        case WEBCAM_FMT_UYVY:
            convert_yuyv(&t, out, dst);
            return WEBCAM_OK;

        case WEBCAM_FMT_YUV420:
        case WEBCAM_FMT_NV12:
            convert_planar(&t, out, dst);
            return WEBCAM_OK;

        case WEBCAM_FMT_MJPEG: {
            if (!webcam_internal_has_mjpeg() || src->size <= 0) return WEBCAM_ERR_UNSUPPORTED;
            int w = 0, h = 0;
            unsigned char *rgba = webcam_internal_mjpeg_to_rgba(src->data, (size_t)src->size, &w, &h);
            if (!rgba) return WEBCAM_ERR_FORMAT;
            if (w != src->width || h != src->height) { free(rgba); return WEBCAM_ERR_FORMAT; }
            WebcamSrc f = { rgba, w, h, w * h * 4, WEBCAM_FMT_RGB32, w * 4 };
            convert_packed_rgb(&f, out, dst);
            free(rgba);
            return WEBCAM_OK;
        }
        default:
            return WEBCAM_ERR_UNSUPPORTED;
    }
}

void webcam_internal_uyvy_to_yuyv(const unsigned char *src, int src_stride, int w, int h,
                                  unsigned char *dst) {
    for (int y = 0; y < h; y++) {
        const unsigned char *s = src + (size_t)y * (size_t)src_stride;
        unsigned char *d = dst + (size_t)y * (size_t)w * 2u;
        for (int x = 0; x + 1 < w; x += 2, s += 4, d += 4) {
            d[0] = s[1]; d[1] = s[0]; d[2] = s[3]; d[3] = s[2];
        }
    }
}

void webcam_internal_pack_nv12(const unsigned char *y, int ystride, const unsigned char *uv, int uvstride,
                               int w, int h, unsigned char *dst) {
    for (int r = 0; r < h; r++)
        memcpy(dst + (size_t)r * (size_t)w, y + (size_t)r * (size_t)ystride, (size_t)w);
    unsigned char *d = dst + (size_t)w * (size_t)h;
    for (int r = 0; r < (h + 1) / 2; r++)
        memcpy(d + (size_t)r * (size_t)w, uv + (size_t)r * (size_t)uvstride, (size_t)w);
}

WEBCAM_API int webcam_convert_frame(const WebcamFrame *src, int stride, WebcamPixelFormat out,
                                    unsigned char *dst, size_t dst_size) {
    if (!src) return WEBCAM_ERR_INVALID_ARG;
    WebcamSrc s = { src->data, src->width, src->height, src->size, src->format, stride };
    return webcam_internal_convert(&s, out, dst, dst_size);
}

/* ── Parametros normalizados (sobre la API por plataforma) ─────────────── */
static long round_to_long(double x) { return (long)(x < 0.0 ? x - 0.5 : x + 0.5); }

WEBCAM_API int webcam_get_parameter_normalized(Webcam *cam, WebcamParameter param, double *value) {
    if (!value) return WEBCAM_ERR_INVALID_ARG;
    WebcamParamRange r;
    long v;
    int rc = webcam_get_parameter_range(cam, param, &r);
    if (rc != WEBCAM_OK) return rc;
    rc = webcam_get_parameter_ex(cam, param, &v);
    if (rc != WEBCAM_OK) return rc;
    *value = (r.max > r.min) ? (double)(v - r.min) / (double)(r.max - r.min) : 0.0;
    if (*value < 0.0) *value = 0.0;
    if (*value > 1.0) *value = 1.0;
    return WEBCAM_OK;
}

WEBCAM_API int webcam_set_parameter_normalized(Webcam *cam, WebcamParameter param, double value) {
    WebcamParamRange r;
    int rc = webcam_get_parameter_range(cam, param, &r);
    if (rc != WEBCAM_OK) return rc;
    if (value < 0.0) value = 0.0;
    if (value > 1.0) value = 1.0;

    double raw = (double)r.min + value * (double)(r.max - r.min);
    long v = round_to_long(raw);
    if (r.step > 1) v = r.min + round_to_long((double)(v - r.min) / (double)r.step) * r.step;
    if (v < r.min) v = r.min;
    if (v > r.max) v = r.max;
    return webcam_set_parameter(cam, param, v);
}
