// ============================================================================
// test_abi_v1.c - Compatibilidad binaria con la libreria ORIGINAL (v1)
//
// Solo incluye la cabecera v1 original (tests/legacy/webcam_v1.h): simula un binding externo
// (r3forth, ctypes, etc.) que reserva memoria segun el layout original y llama a la libreria
// nueva. Si la libreria escribe fuera de ese layout, los canarios lo detectan.
// ============================================================================
#include "legacy/webcam_v1.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; \
    printf("  FALLO %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Layout de asciiwebcam.r3:  #camdata 0 0 0 0   (4 celdas de 8 bytes) seguido de  #scrw 80 #scrh 25 */
typedef struct { unsigned char camdata[32]; long long scrw, scrh; } R3Mem;

int main(void) {
    printf("layout v1\n");
    CHECK(sizeof(WebcamFrame) == 32);
    CHECK(offsetof(WebcamFrame, data) == 0 && offsetof(WebcamFrame, width) == 8);
    CHECK(offsetof(WebcamFrame, height) == 12 && offsetof(WebcamFrame, size) == 16);
    CHECK(offsetof(WebcamFrame, format) == 20 && offsetof(WebcamFrame, timestamp_ms) == 24);
    CHECK(sizeof(WebcamInfo) == 388 && offsetof(WebcamInfo, name) == 4 && offsetof(WebcamInfo, path) == 132);
    CHECK(sizeof(WebcamFormatInfo) == 16);
    CHECK(sizeof(WebcamCapabilities) == 32 && offsetof(WebcamCapabilities, format_count) == 8);
    CHECK(offsetof(WebcamCapabilities, max_width) == 12 && offsetof(WebcamCapabilities, min_height) == 24);
    CHECK(WEBCAM_FMT_RGB24 == 0 && WEBCAM_FMT_RGB32 == 1 && WEBCAM_FMT_YUYV == 2);
    CHECK(WEBCAM_FMT_YUV420 == 3 && WEBCAM_FMT_MJPEG == 4);
    CHECK(WEBCAM_PARAM_BRIGHTNESS == 1 && WEBCAM_PARAM_SHARPNESS == 8);

    printf("captura sobre memoria estilo r3forth\n");
    R3Mem m; memset(&m, 0, sizeof m); m.scrw = 80; m.scrh = 25;
    int n = 0;
    WebcamInfo *l = webcam_list_devices(&n);
    CHECK(l && n >= 1);
    int idx = l ? l[0].index : 0;
    webcam_free_list(l);

    WebcamCapabilities *c = webcam_query_capabilities(idx);
    CHECK(c != NULL);
    for (int i = 0; c && i < c->format_count; i++) CHECK(c->formats[i].format <= WEBCAM_FMT_MJPEG);
    webcam_free_capabilities(c);

    Webcam *cam = webcam_open(640, 480, idx, WEBCAM_FMT_YUYV);
    CHECK(cam != NULL);
    if (cam) {
        for (int i = 0; i < 3; i++) {
            int rc = webcam_capture(cam, (WebcamFrame*)m.camdata);
            CHECK(rc == 0);
            const WebcamFrame *f = (const WebcamFrame*)m.camdata;
            CHECK(f->data != NULL && f->width == 640 && f->height == 480 && f->size == 640 * 480 * 2);
            CHECK(f->format == WEBCAM_FMT_YUYV);
            CHECK(m.scrw == 80 && m.scrh == 25);          /* el canario NO debe tocarse */
            webcam_release_frame(cam);
        }
        CHECK(webcam_get_actual_width(cam) == 640 && webcam_get_actual_height(cam) == 480);
        CHECK(webcam_get_format(cam) == WEBCAM_FMT_YUYV);
        CHECK(webcam_get_parameter(cam, WEBCAM_PARAM_BRIGHTNESS) >= 0);
        CHECK(webcam_set_parameter(cam, WEBCAM_PARAM_BRIGHTNESS, 100) == 0);
        webcam_close(cam);
    }
    printf("\n%d comprobaciones, %d fallos\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
