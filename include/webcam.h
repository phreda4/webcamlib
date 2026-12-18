// ============================================================================
// webcam.h - Libreria de captura de webcam (Linux V4L2 / Windows Media Foundation)
// ============================================================================
#ifndef WEBCAM_H
#define WEBCAM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Version de la API (cambia al romper compatibilidad binaria) */
#define WEBCAM_API_VERSION 2

/* ── Exportacion de simbolos ───────────────────────────────────────────── */
#if defined(WEBCAM_STATIC)
  #define WEBCAM_API
#elif defined(_WIN32)
  #ifdef BUILDING_DLL
    #define WEBCAM_API __declspec(dllexport)
  #else
    #define WEBCAM_API __declspec(dllimport)
  #endif
#elif defined(__GNUC__) || defined(__clang__)
  #define WEBCAM_API __attribute__((visibility("default")))
#else
  #define WEBCAM_API
#endif

/* ── Codigos de error ──────────────────────────────────────────────────── */
/* Las funciones que devuelven int retornan 0 (WEBCAM_OK) o un codigo < 0.
 * Las que devuelven puntero retornan NULL; la causa queda en webcam_last_error(). */
typedef enum {
    WEBCAM_OK                = 0,
    WEBCAM_ERR_GENERIC       = -1,
    WEBCAM_ERR_TIMEOUT       = -2,
    WEBCAM_ERR_INVALID_ARG   = -3,
    WEBCAM_ERR_NO_DEVICE     = -4,   /* indice inexistente / no se puede abrir */
    WEBCAM_ERR_DISCONNECTED  = -5,   /* la camara fue desconectada: usar webcam_reopen() */
    WEBCAM_ERR_UNSUPPORTED   = -6,   /* funcion/control/formato no soportado */
    WEBCAM_ERR_BUSY          = -7,   /* dispositivo en uso por otro proceso */
    WEBCAM_ERR_FORMAT        = -8,   /* no se pudo negociar un formato utilizable */
    WEBCAM_ERR_NOMEM         = -9,
    WEBCAM_ERR_IO            = -10
} WebcamError;

/* ── Formatos de pixel ─────────────────────────────────────────────────── */
/* Orden de bytes EN MEMORIA, identico en todas las plataformas:
 *   RGB24 : R,G,B          BGR24 : B,G,R
 *   RGB32 : R,G,B,A (A=255) BGR32 : B,G,R,A (A=255 o ignorado)
 *   YUYV  : Y0,U,Y1,V      YUV420: plano Y + plano U + plano V (I420)
 *   NV12  : plano Y + plano UV intercalado
 *   MJPEG : JPEG comprimido
 *
 * Si la camara no entrega nativamente un formato RGB/BGR, la libreria negocia
 * YUYV/MJPEG/NV12 y convierte por software (en ese caso NO hay zero-copy). */
typedef enum {
    WEBCAM_FMT_RGB24  = 0,
    WEBCAM_FMT_RGB32  = 1,
    WEBCAM_FMT_YUYV   = 2,
    WEBCAM_FMT_YUV420 = 3,
    WEBCAM_FMT_MJPEG  = 4,
    WEBCAM_FMT_NV12   = 5,
    WEBCAM_FMT_BGR24  = 6,
    WEBCAM_FMT_BGR32  = 7
} WebcamPixelFormat;

typedef struct Webcam Webcam;

/* Frame zero-copy: `data` apunta al buffer del driver.
 *  - Solo lectura; valido hasta webcam_release_frame() / proximo webcam_capture().
 *  - Fila r (formatos empaquetados y plano Y) = data + r * stride.
 *    `stride` puede ser NEGATIVO (imagen bottom-up): `data` apunta a la fila
 *    superior de la imagen y las filas siguientes estan en direcciones menores.
 *  - Planos de croma: YUV420 -> U en data+|stride|*height, stride/2; V a continuacion.
 *                     NV12   -> UV en data+|stride|*height, mismo stride.
 *  - `timestamp_ms`: reloj monotonico en milisegundos, origen no definido. */
typedef struct {
    const unsigned char *data;
    int width;
    int height;
    int size;                     /* bytes validos en data */
    WebcamPixelFormat format;
    uint64_t timestamp_ms;
    int stride;                   /* bytes por fila (con signo) */
} WebcamFrame;

typedef struct {
    int index;                    /* usar este valor en webcam_open / query_capabilities */
    char name[128];               /* nombre legible (UTF-8) */
    char path[256];               /* /dev/videoN o symbolic link de Windows */
} WebcamInfo;

typedef struct {
    WebcamPixelFormat format;
    int width;
    int height;
    int fps;
} WebcamFormatInfo;

typedef struct {
    WebcamFormatInfo *formats;
    int format_count;
    int max_width;
    int max_height;
    int min_width;
    int min_height;
} WebcamCapabilities;

typedef enum {
    WEBCAM_PARAM_BRIGHTNESS    = 1,
    WEBCAM_PARAM_CONTRAST      = 2,
    WEBCAM_PARAM_SATURATION    = 3,
    WEBCAM_PARAM_EXPOSURE      = 4,
    WEBCAM_PARAM_FOCUS         = 5,
    WEBCAM_PARAM_ZOOM          = 6,
    WEBCAM_PARAM_GAIN          = 7,
    WEBCAM_PARAM_SHARPNESS     = 8,
    WEBCAM_PARAM_WHITE_BALANCE = 9
} WebcamParameter;

typedef struct {
    long min;
    long max;
    long step;
    long def;
    int  has_auto;                /* 1 si webcam_set_auto() es aplicable */
} WebcamParamRange;

/* ── Informacion general ───────────────────────────────────────────────── */
WEBCAM_API const char* webcam_version_string(void);
WEBCAM_API int         webcam_api_version(void);
WEBCAM_API int         webcam_last_error(void);          /* por hilo */
WEBCAM_API const char* webcam_strerror(int err);

/* ── Enumeracion ───────────────────────────────────────────────────────── */
WEBCAM_API WebcamInfo* webcam_list_devices(int *count);
WEBCAM_API void        webcam_free_list(WebcamInfo *list);

/* ── Capacidades ───────────────────────────────────────────────────────── */
WEBCAM_API WebcamCapabilities* webcam_query_capabilities(int device_index);
WEBCAM_API void                webcam_free_capabilities(WebcamCapabilities *caps);
/* Prioridad: 1) formato exacto  2) menor distancia de resolucion  3) fps >= 30 mas cercano.
 * Devuelve un puntero DENTRO de caps (no liberar) o NULL. */
WEBCAM_API WebcamFormatInfo* webcam_find_best_format(
    WebcamCapabilities *caps, int preferred_width, int preferred_height,
    WebcamPixelFormat preferred_format);

/* ── Ciclo de vida ─────────────────────────────────────────────────────── */
/* Si el formato pedido no es nativo, se negocia otro y se convierte (RGB/BGR)
 * o se usa el que entregue el driver (YUV/MJPEG): ver webcam_get_format(). */
WEBCAM_API Webcam* webcam_open(int width, int height, int device_index,
                               WebcamPixelFormat format);
WEBCAM_API int     webcam_capture(Webcam *cam, WebcamFrame *frame);
WEBCAM_API void    webcam_release_frame(Webcam *cam);
WEBCAM_API void    webcam_close(Webcam *cam);
/* Reabre el mismo dispositivo con los mismos parametros (tras WEBCAM_ERR_DISCONNECTED).
 * El puntero Webcam* sigue siendo valido; los frames previos quedan invalidados. */
WEBCAM_API int     webcam_reopen(Webcam *cam);
/* Timeout de webcam_capture en ms (defecto 2000). En Windows es "mejor esfuerzo":
 * ReadSample es bloqueante, el timeout acota los reintentos ante samples vacios. */
WEBCAM_API int     webcam_set_timeout(Webcam *cam, int timeout_ms);

/* ── Informacion de la camara abierta ──────────────────────────────────── */
WEBCAM_API int               webcam_get_actual_width(Webcam *cam);
WEBCAM_API int               webcam_get_actual_height(Webcam *cam);
WEBCAM_API WebcamPixelFormat webcam_get_format(Webcam *cam);

/* ── Controles ─────────────────────────────────────────────────────────── */
/* webcam_get_parameter devuelve -1 ante error, pero -1 puede ser un valor valido:
 * preferir webcam_get_parameter_ex. webcam_set_parameter desactiva el modo
 * automatico del control (si lo tiene) antes de escribir. */
WEBCAM_API long webcam_get_parameter(Webcam *cam, WebcamParameter param);
WEBCAM_API int  webcam_get_parameter_ex(Webcam *cam, WebcamParameter param, long *value);
WEBCAM_API int  webcam_set_parameter(Webcam *cam, WebcamParameter param, long value);
WEBCAM_API int  webcam_set_auto(Webcam *cam, WebcamParameter param, int is_auto);
WEBCAM_API int  webcam_get_parameter_range(Webcam *cam, WebcamParameter param,
                                           WebcamParamRange *range);
/* Valores normalizados 0.0 .. 1.0 (independientes de la plataforma) */
WEBCAM_API int  webcam_get_parameter_normalized(Webcam *cam, WebcamParameter param, double *value);
WEBCAM_API int  webcam_set_parameter_normalized(Webcam *cam, WebcamParameter param, double value);

/* ── Conversion por software ───────────────────────────────────────────── */
/* Destino: RGB24, RGB32, BGR24 o BGR32, filas contiguas (sin padding).
 * Origen: cualquier formato de WebcamPixelFormat (MJPEG requiere el decodificador
 * incluido, opcion WEBCAM_ENABLE_MJPEG_DECODE). */
WEBCAM_API size_t webcam_convert_size(int width, int height, WebcamPixelFormat out);
WEBCAM_API int    webcam_convert_frame(const WebcamFrame *src, WebcamPixelFormat out,
                                       unsigned char *dst, size_t dst_size);

#ifdef __cplusplus
}
#endif

#endif /* WEBCAM_H */
