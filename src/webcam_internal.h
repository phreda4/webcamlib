// webcam_internal.h - declaraciones privadas compartidas entre backends (NO exportadas)
#ifndef WEBCAM_INTERNAL_H
#define WEBCAM_INTERNAL_H

#include "webcam.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEBCAM_DEFAULT_TIMEOUT_MS 2000

/* Registra el ultimo error del hilo actual y lo devuelve (para `return set_err(...)`). */
int webcam_internal_set_error(int err);

/* Bytes por pixel de formatos empaquetados (0 si es planar/comprimido). */
int    webcam_internal_bpp(WebcamPixelFormat f);
/* Stride minimo de la primera fila/plano. */
int    webcam_internal_min_stride(WebcamPixelFormat f, int width);
/* Tamano total de un frame sin comprimir (planar incluido); para MJPEG devuelve 0. */
size_t webcam_internal_frame_size(WebcamPixelFormat f, int width, int height, int stride);
/* 1 si el formato puede entregarse como RGB/BGR convertido por software. */
int    webcam_internal_is_rgb_family(WebcamPixelFormat f);

/* Decodificador MJPEG -> RGBA. Devuelve buffer malloc (liberar con free) o NULL. */
int    webcam_internal_has_mjpeg(void);
unsigned char* webcam_internal_mjpeg_to_rgba(const unsigned char *data, size_t size,
                                             int *w, int *h);

/* Normalizacion (implementadas en common sobre get/set_parameter_ex) */

#ifdef __cplusplus
}
#endif
#endif
