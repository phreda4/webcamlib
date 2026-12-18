// webcam_internal.h - declaraciones privadas compartidas entre backends (NO exportadas)
#ifndef WEBCAM_INTERNAL_H
#define WEBCAM_INTERNAL_H

#include "webcam.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEBCAM_DEFAULT_TIMEOUT_MS 2000

/* Frame de origen para conversiones (incluye el stride, que NO esta en WebcamFrame). */
typedef struct {
    const unsigned char *data;   /* primera fila en memoria */
    int width, height;
    int size;                    /* bytes validos (necesario para MJPEG) */
    WebcamPixelFormat format;
    int stride;                  /* con signo; 0 = sin relleno. <0 = bottom-up */
} WebcamSrc;

/* Registra el ultimo error del hilo actual y lo devuelve (para `return set_err(...)`). */
int webcam_internal_set_error(int err);

/* Bytes por pixel de formatos empaquetados (0 si es planar/comprimido). */
int    webcam_internal_bpp(WebcamPixelFormat f);
/* Stride minimo (positivo) de la primera fila/plano. */
int    webcam_internal_min_stride(WebcamPixelFormat f, int width);
/* Tamano total de un frame sin comprimir (planar incluido); MJPEG -> 0. */
size_t webcam_internal_frame_size(WebcamPixelFormat f, int width, int height, int stride);
/* 1 si es RGB24/RGB32/BGR24/BGR32. */
int    webcam_internal_is_rgb_family(WebcamPixelFormat f);
/* Conversion a RGB24/RGB32/BGR24/BGR32 (dst contiguo). */
int    webcam_internal_convert(const WebcamSrc *src, WebcamPixelFormat out,
                               unsigned char *dst, size_t dst_size);

/* UYVY -> YUYV (intercambia los bytes de cada par). dst contiguo, stride w*2. */
void   webcam_internal_uyvy_to_yuyv(const unsigned char *src, int src_stride, int w, int h,
                                    unsigned char *dst);
/* Copia un NV12 de dos planos separados (cada uno con su stride) a un buffer contiguo con
 * stride w. dst necesita w*h + w*((h+1)/2) bytes. Un CVPixelBuffer no garantiza planos contiguos. */
void   webcam_internal_pack_nv12(const unsigned char *y, int ystride,
                                 const unsigned char *uv, int uvstride,
                                 int w, int h, unsigned char *dst);

/* Implementada por cada backend. extended=0 -> solo formatos de la API original. */
WebcamCapabilities* webcam_internal_query_capabilities(int device_index, int extended);

/* Decodificador MJPEG -> RGBA. Devuelve buffer malloc (liberar con free) o NULL. */
int    webcam_internal_has_mjpeg(void);
unsigned char* webcam_internal_mjpeg_to_rgba(const unsigned char *data, size_t size,
                                             int *w, int *h);

#ifdef __cplusplus
}
#endif
#endif
