// ============================================================================
// test_main.c - Pruebas sin hardware (backend simulado + codigo comun)
// ============================================================================
#include "webcam.h"
#include "webcam_fake.h"
#include "webcam_internal.h"
#include "mjpeg_data.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; \
    printf("  FALLO %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int near(int a, int b, int tol) { return abs(a - b) <= tol; }
static int px_is(const unsigned char *p, int r, int g, int b, int tol) {
    return near(p[0], r, tol) && near(p[1], g, tol) && near(p[2], b, tol);
}

/* Verifica los 4 cuadrantes (rojo, verde / azul, blanco) de un frame RGB/BGR */
static void check_quadrants(const WebcamFrame *f, int stride, int bgr) {
    int bpp = (f->format == WEBCAM_FMT_RGB24 || f->format == WEBCAM_FMT_BGR24) ? 3 : 4;
    int w = f->width, h = f->height;
    int pts[4][2] = { {w/4, h/4}, {3*w/4, h/4}, {w/4, 3*h/4}, {3*w/4, 3*h/4} };
    int rgb[4][3] = { {255,0,0}, {0,255,0}, {0,0,255}, {255,255,255} };
    for (int i = 0; i < 4; i++) {
        const unsigned char *p = f->data + (size_t)pts[i][1] * stride + (size_t)pts[i][0] * bpp;
        int r = bgr ? p[2] : p[0], b = bgr ? p[0] : p[2];
        unsigned char t[3] = { (unsigned char)r, p[1], (unsigned char)b };
        CHECK(px_is(t, rgb[i][0], rgb[i][1], rgb[i][2], 10));
        if (bpp == 4) CHECK(p[3] == 255);
    }
}

static void test_info(void) {
    printf("info\n");
    CHECK(webcam_api_version() == WEBCAM_API_VERSION);
    CHECK(webcam_version_string() && strlen(webcam_version_string()) >= 5);
    CHECK(strcmp(webcam_strerror(WEBCAM_OK), "OK") == 0);
    CHECK(strlen(webcam_strerror(WEBCAM_ERR_TIMEOUT)) > 0);
    CHECK(strlen(webcam_strerror(-12345)) > 0);

    /* ABI: WebcamFrame congelado en 32 bytes, timestamp en el offset 24 (bindings como r3forth) */
    CHECK(sizeof(WebcamFrame) == 32);
    CHECK(offsetof(WebcamFrame, timestamp_ms) == 24);
    /* webcam_calc_frame_size (exportada desde la v1) */
    CHECK(webcam_calc_frame_size(WEBCAM_FMT_YUYV, 640, 480, 0) == 640u * 480u * 2u);
    CHECK(webcam_calc_frame_size(WEBCAM_FMT_YUV420, 640, 480, 0) == 640u * 480u * 3u / 2u);
    CHECK(webcam_calc_frame_size(WEBCAM_FMT_RGB24, 640, 480, 0) == 640u * 480u * 3u);
    CHECK(webcam_calc_frame_size(WEBCAM_FMT_MJPEG, 640, 480, 12345) == 12345u);
}

static void test_enum_caps(void) {
    printf("enumeracion y capacidades\n");
    int n = 0;
    WebcamInfo *l = webcam_list_devices(&n);
    CHECK(l && n == 2);
    if (l) { CHECK(l[1].index == 1); CHECK(strstr(l[0].name, "Fake")); }
    webcam_free_list(l);

    /* API original: solo formatos 0..4 (los bindings existentes no conocen NV12) */
    WebcamCapabilities *c = webcam_query_capabilities(0);
    CHECK(c && c->format_count == 3 && c->max_width == 1280 && c->min_width == 640);
    for (int i = 0; c && i < c->format_count; i++) CHECK((int)c->formats[i].format <= (int)WEBCAM_FMT_MJPEG);
    webcam_free_capabilities(c);

    /* Extendido: incluye NV12 */
    c = webcam_query_capabilities_ex(0, WEBCAM_CAPS_EXTENDED);
    CHECK(c && c->format_count == 4 && c->max_width == 1280 && c->min_width == 640);
    if (c) {
        WebcamFormatInfo *b = webcam_find_best_format(c, 1280, 720, WEBCAM_FMT_YUYV);
        CHECK(b && b->width == 1280 && b->format == WEBCAM_FMT_YUYV && b->fps == 15);
        b = webcam_find_best_format(c, 640, 480, WEBCAM_FMT_NV12);
        CHECK(b && b->format == WEBCAM_FMT_NV12);
        b = webcam_find_best_format(c, 1920, 1080, WEBCAM_FMT_YUV420);   /* formato manda sobre resolucion */
        CHECK(b && b->format == WEBCAM_FMT_YUV420);
    }
    webcam_free_capabilities(c);
    c = webcam_query_capabilities_ex(0, 0);                          /* sin flag = legacy */
    CHECK(c && c->format_count == 3);
    webcam_free_capabilities(c);
    CHECK(webcam_query_capabilities(99) == NULL);
    CHECK(webcam_last_error() == WEBCAM_ERR_NO_DEVICE);
    CHECK(webcam_find_best_format(NULL, 1, 1, WEBCAM_FMT_YUYV) == NULL);

    /* Desempate por fps: preferir >= 30 mas cercano a 30 */
    WebcamFormatInfo fm[3] = { {WEBCAM_FMT_YUYV,640,480,15}, {WEBCAM_FMT_YUYV,640,480,60}, {WEBCAM_FMT_YUYV,640,480,30} };
    WebcamCapabilities fake = { fm, 3, 640, 480, 640, 480 };
    CHECK(webcam_find_best_format(&fake, 640, 480, WEBCAM_FMT_YUYV)->fps == 30);
    fm[2].fps = 24;
    CHECK(webcam_find_best_format(&fake, 640, 480, WEBCAM_FMT_YUYV)->fps == 60);
    fm[1].fps = 10;
    CHECK(webcam_find_best_format(&fake, 640, 480, WEBCAM_FMT_YUYV)->fps == 24);
}

static void test_capture_native(void) {
    printf("captura nativa (zero-copy)\n");
    Webcam *cam = webcam_open(640, 480, 0, WEBCAM_FMT_YUYV);
    CHECK(cam != NULL);
    if (!cam) return;
    CHECK(webcam_get_actual_width(cam) == 640 && webcam_get_actual_height(cam) == 480);
    CHECK(webcam_get_format(cam) == WEBCAM_FMT_YUYV);

    uint64_t last = 0;
    for (int i = 0; i < 5; i++) {
        WebcamFrame f;
        CHECK(webcam_capture(cam, &f) == WEBCAM_OK);
        CHECK(f.size == 640 * 480 * 2 && webcam_get_stride(cam) == 640 * 2 && f.format == WEBCAM_FMT_YUYV);
        CHECK(f.timestamp_ms > last);
        last = f.timestamp_ms;
        webcam_release_frame(cam);
    }
    WebcamFrame f; unsigned char *rgb = malloc(webcam_convert_size(640, 480, WEBCAM_FMT_RGB24));
    CHECK(webcam_capture(cam, &f) == 0 && rgb);
    CHECK(webcam_convert_frame(&f, webcam_get_stride(cam), WEBCAM_FMT_RGB24, rgb, webcam_convert_size(640, 480, WEBCAM_FMT_RGB24)) == 0);
    WebcamFrame o = { rgb, 640, 480, 640*480*3, WEBCAM_FMT_RGB24, 0 };
    check_quadrants(&o, 640 * 3, 0);
    free(rgb);
    webcam_close(cam);
}

static void test_soft_conversion(void) {
    printf("negociacion + conversion por software\n");
    static const struct { WebcamPixelFormat f; int bgr; } cases[] = {
        { WEBCAM_FMT_RGB24, 0 }, { WEBCAM_FMT_BGR24, 1 }, { WEBCAM_FMT_RGB32, 0 }, { WEBCAM_FMT_BGR32, 1 } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        Webcam *cam = webcam_open(640, 480, 1, cases[i].f);
        CHECK(cam != NULL);
        if (!cam) continue;
        WebcamFrame f;
        CHECK(webcam_get_format(cam) == cases[i].f);
        CHECK(webcam_capture(cam, &f) == WEBCAM_OK);
        CHECK(f.format == cases[i].f);
        check_quadrants(&f, webcam_get_stride(cam), cases[i].bgr);
        webcam_close(cam);
    }
    /* Formatos planares nativos convertidos a mano */
    WebcamPixelFormat planar[] = { WEBCAM_FMT_NV12, WEBCAM_FMT_YUV420 };
    for (int i = 0; i < 2; i++) {
        Webcam *cam = webcam_open(640, 480, 0, planar[i]);
        CHECK(cam != NULL);
        if (!cam) continue;
        WebcamFrame f; size_t n = webcam_convert_size(640, 480, WEBCAM_FMT_RGB24);
        unsigned char *rgb = malloc(n);
        CHECK(webcam_capture(cam, &f) == 0 && f.size == 640 * 480 * 3 / 2);
        CHECK(webcam_convert_frame(&f, webcam_get_stride(cam), WEBCAM_FMT_RGB24, rgb, n) == 0);
        WebcamFrame o = { rgb, 640, 480, (int)n, WEBCAM_FMT_RGB24, 0 };
        check_quadrants(&o, 640 * 3, 0);
        free(rgb);
        webcam_close(cam);
    }
}

static void test_negotiation(void) {
    printf("resolucion negociada\n");
    Webcam *cam = webcam_open(1000, 700, 0, WEBCAM_FMT_YUYV);   /* el driver ajusta a 1280x720 */
    CHECK(cam && webcam_get_actual_width(cam) == 1280 && webcam_get_actual_height(cam) == 720);
    webcam_close(cam);
    CHECK(webcam_open(640, 480, 0, WEBCAM_FMT_MJPEG) == NULL);
    CHECK(webcam_last_error() == WEBCAM_ERR_FORMAT);
}

static void test_params(void) {
    printf("controles\n");
    Webcam *cam = webcam_open(640, 480, 0, WEBCAM_FMT_YUYV);
    if (!cam) { CHECK(cam != NULL); return; }
    WebcamParamRange r; long v = 0; double d = 0;

    CHECK(webcam_get_parameter_range(cam, WEBCAM_PARAM_BRIGHTNESS, &r) == 0 && r.min == 0 && r.max == 255 && !r.has_auto);
    CHECK(webcam_get_parameter_range(cam, WEBCAM_PARAM_EXPOSURE, &r) == 0 && r.has_auto);
    CHECK(webcam_set_parameter(cam, WEBCAM_PARAM_BRIGHTNESS, 200) == 0);
    CHECK(webcam_get_parameter_ex(cam, WEBCAM_PARAM_BRIGHTNESS, &v) == 0 && v == 200);
    CHECK(webcam_get_parameter(cam, WEBCAM_PARAM_BRIGHTNESS) == 200);
    CHECK(webcam_set_parameter(cam, WEBCAM_PARAM_BRIGHTNESS, 9999) == WEBCAM_ERR_INVALID_ARG);

    CHECK(webcam_set_parameter_normalized(cam, WEBCAM_PARAM_BRIGHTNESS, 0.5) == 0);
    CHECK(webcam_get_parameter_ex(cam, WEBCAM_PARAM_BRIGHTNESS, &v) == 0 && v == 128);
    CHECK(webcam_get_parameter_normalized(cam, WEBCAM_PARAM_BRIGHTNESS, &d) == 0 && d > 0.49 && d < 0.51);
    /* step=5: el valor se ajusta al multiplo valido */
    CHECK(webcam_set_parameter_normalized(cam, WEBCAM_PARAM_FOCUS, 0.5) == 0);
    CHECK(webcam_get_parameter_ex(cam, WEBCAM_PARAM_FOCUS, &v) == 0 && v % 5 == 0 && v == 125);
    CHECK(webcam_set_parameter_normalized(cam, WEBCAM_PARAM_FOCUS, 7.0) == 0);       /* se satura a 1.0 */
    CHECK(webcam_get_parameter_ex(cam, WEBCAM_PARAM_FOCUS, &v) == 0 && v == 250);

    CHECK(webcam_set_auto(cam, WEBCAM_PARAM_EXPOSURE, 1) == 0);
    CHECK(webcam_set_auto(cam, WEBCAM_PARAM_BRIGHTNESS, 1) == WEBCAM_ERR_UNSUPPORTED);
    CHECK(webcam_get_parameter_range(cam, (WebcamParameter)99, &r) == WEBCAM_ERR_UNSUPPORTED);
    CHECK(webcam_get_parameter_range(NULL, WEBCAM_PARAM_ZOOM, &r) != 0);
    webcam_close(cam);
}

static void test_disconnect(void) {
    printf("desconexion y reapertura\n");
    Webcam *cam = webcam_open(640, 480, 0, WEBCAM_FMT_RGB24);
    if (!cam) { CHECK(cam != NULL); return; }
    WebcamFrame f;
    CHECK(webcam_capture(cam, &f) == 0);
    webcam_fake_set_disconnected(cam, 1);
    CHECK(webcam_capture(cam, &f) == WEBCAM_ERR_DISCONNECTED);
    CHECK(webcam_last_error() == WEBCAM_ERR_DISCONNECTED);
    CHECK(webcam_reopen(cam) == 0);
    CHECK(webcam_capture(cam, &f) == 0 && f.format == WEBCAM_FMT_RGB24);
    CHECK(webcam_set_timeout(cam, 500) == 0 && webcam_set_timeout(cam, -1) != 0);
    webcam_close(cam);
}

static void test_invalid(void) {
    printf("argumentos invalidos\n");
    CHECK(webcam_open(0, 480, 0, WEBCAM_FMT_YUYV) == NULL && webcam_last_error() == WEBCAM_ERR_INVALID_ARG);
    CHECK(webcam_open(640, 480, -1, WEBCAM_FMT_YUYV) == NULL);
    CHECK(webcam_open(640, 480, 7, WEBCAM_FMT_YUYV) == NULL && webcam_last_error() == WEBCAM_ERR_NO_DEVICE);
    WebcamFrame f;
    CHECK(webcam_capture(NULL, &f) == WEBCAM_ERR_INVALID_ARG);
    webcam_close(NULL); webcam_release_frame(NULL);
    unsigned char buf[16];
    CHECK(webcam_convert_frame(NULL, 0, WEBCAM_FMT_RGB24, buf, sizeof buf) == WEBCAM_ERR_INVALID_ARG);
    WebcamFrame y = { buf, 4, 2, 16, WEBCAM_FMT_YUYV, 0 };
    CHECK(webcam_convert_frame(&y, 8, WEBCAM_FMT_YUYV, buf, sizeof buf) == WEBCAM_ERR_UNSUPPORTED); /* destino no RGB */
    CHECK(webcam_convert_frame(&y, 8, WEBCAM_FMT_RGB24, buf, 4) == WEBCAM_ERR_INVALID_ARG);           /* destino chico */
    WebcamFrame odd = { buf, 3, 2, 16, WEBCAM_FMT_YUYV, 0 };
    unsigned char big[64];
    CHECK(webcam_convert_frame(&odd, 8, WEBCAM_FMT_RGB24, big, sizeof big) == WEBCAM_ERR_FORMAT);     /* ancho impar */
    CHECK(webcam_convert_size(0, 10, WEBCAM_FMT_RGB24) == 0);
    CHECK(webcam_convert_size(2, 2, WEBCAM_FMT_YUYV) == 0);
}

static void test_negative_stride(void) {
    printf("stride negativo (bottom-up, data = primera fila en memoria)\n");
    /* Imagen BGR24 2x2 bottom-up: en memoria primero la fila INFERIOR */
    unsigned char mem[12] = {
        /* fila inferior (azul, blanco) */ 255,0,0,  255,255,255,
        /* fila superior (rojo, verde)  */ 0,0,255,  0,255,0 };
    WebcamFrame f = { mem, 2, 2, 12, WEBCAM_FMT_BGR24, 0 };
    unsigned char out[12];
    CHECK(webcam_convert_frame(&f, -6, WEBCAM_FMT_RGB24, out, sizeof out) == 0);
    /* top-down esperado: fila 0 = rojo, verde ; fila 1 = azul, blanco */
    CHECK(px_is(out + 0, 255, 0, 0, 0) && px_is(out + 3, 0, 255, 0, 0));
    CHECK(px_is(out + 6, 0, 0, 255, 0) && px_is(out + 9, 255, 255, 255, 0));
    /* Con stride positivo las mismas filas se leen tal cual estan en memoria */
    CHECK(webcam_convert_frame(&f, 6, WEBCAM_FMT_RGB24, out, sizeof out) == 0);
    CHECK(px_is(out + 0, 0, 0, 255, 0) && px_is(out + 9, 0, 255, 0, 0));
}

static void test_uyvy_and_pack(void) {
    printf("UYVY, NV12 de dos planos (backend macOS)\n");
    /* 4x2: dos pixeles rojos y dos verdes por fila. UYVY = U,Y0,V,Y1 */
    unsigned char uyvy[2][8 + 4];                       /* stride 12: 4 bytes de relleno */
    for (int r = 0; r < 2; r++) {
        unsigned char row[12] = { 90,82,240,82,  54,145,34,145,  0xEE,0xEE,0xEE,0xEE };
        memcpy(uyvy[r], row, sizeof row);
    }
    WebcamFrame f = { &uyvy[0][0], 4, 2, 24, WEBCAM_FMT_UYVY, 0 };
    unsigned char rgb[4 * 2 * 3];
    CHECK(webcam_convert_frame(&f, 12, WEBCAM_FMT_RGB24, rgb, sizeof rgb) == 0);
    CHECK(px_is(rgb + 0, 255, 0, 0, 10) && px_is(rgb + 3, 255, 0, 0, 10));
    CHECK(px_is(rgb + 6, 0, 255, 0, 10) && px_is(rgb + 9, 0, 255, 0, 10));
    CHECK(px_is(rgb + 12, 255, 0, 0, 10));              /* segunda fila: respeta el stride */
    CHECK(webcam_calc_frame_size(WEBCAM_FMT_UYVY, 640, 480, 0) == 640u * 480u * 2u);
    CHECK(strlen(webcam_strerror(WEBCAM_ERR_PERMISSION)) > 0);

    /* UYVY -> YUYV y luego convertir da lo mismo que convertir el UYVY directo */
    unsigned char yuyv[4 * 2 * 2], rgb2[4 * 2 * 3];
    webcam_internal_uyvy_to_yuyv(&uyvy[0][0], 12, 4, 2, yuyv);
    CHECK(yuyv[0] == 82 && yuyv[1] == 90 && yuyv[2] == 82 && yuyv[3] == 240);
    WebcamFrame fy = { yuyv, 4, 2, sizeof yuyv, WEBCAM_FMT_YUYV, 0 };
    CHECK(webcam_convert_frame(&fy, 0, WEBCAM_FMT_RGB24, rgb2, sizeof rgb2) == 0);
    CHECK(memcmp(rgb, rgb2, sizeof rgb) == 0);

    /* NV12 con planos separados y strides con relleno -> buffer contiguo */
    unsigned char yp[2][8], uvp[1][8], packed[4 * 2 + 4 * 1];
    memset(yp, 0xAA, sizeof yp); memset(uvp, 0xBB, sizeof uvp);
    for (int r = 0; r < 2; r++) for (int x = 0; x < 4; x++) yp[r][x] = (unsigned char)(10 * r + x);
    for (int x = 0; x < 4; x++) uvp[0][x] = (unsigned char)(100 + x);
    webcam_internal_pack_nv12(&yp[0][0], 8, &uvp[0][0], 8, 4, 2, packed);
    CHECK(packed[0] == 0 && packed[3] == 3 && packed[4] == 10 && packed[7] == 13);
    CHECK(packed[8] == 100 && packed[11] == 103);
}

static void test_mjpeg(void) {
    printf("MJPEG (con y sin tablas Huffman)\n");
#ifndef WEBCAM_TEST_MJPEG
    {   /* Decodificador desactivado en la compilacion: debe informar UNSUPPORTED */
        unsigned char o[64 * 48 * 3];
        WebcamFrame f = { test_jpeg_full, TEST_JPEG_W, TEST_JPEG_H, (int)sizeof test_jpeg_full, WEBCAM_FMT_MJPEG, 0 };
        CHECK(webcam_convert_frame(&f, 0, WEBCAM_FMT_RGB24, o, sizeof o) == WEBCAM_ERR_UNSUPPORTED);
        return;
    }
#endif
    size_t n = webcam_convert_size(TEST_JPEG_W, TEST_JPEG_H, WEBCAM_FMT_RGB24);
    unsigned char *a = malloc(n), *b = malloc(n);
    WebcamFrame f1 = { test_jpeg_full,  TEST_JPEG_W, TEST_JPEG_H, (int)sizeof test_jpeg_full,  WEBCAM_FMT_MJPEG, 0 };
    WebcamFrame f2 = { test_jpeg_nodht, TEST_JPEG_W, TEST_JPEG_H, (int)sizeof test_jpeg_nodht, WEBCAM_FMT_MJPEG, 0 };
    CHECK(a && b);
    CHECK(sizeof test_jpeg_nodht < sizeof test_jpeg_full);
    CHECK(webcam_convert_frame(&f1, 0, WEBCAM_FMT_RGB24, a, n) == 0);
    CHECK(webcam_convert_frame(&f2, 0, WEBCAM_FMT_RGB24, b, n) == 0);   /* sin DHT: se inyectan las tablas */
    CHECK(memcmp(a, b, n) == 0);
    /* Pixel (2,2): x*4%256 = 8, y*5 = 10, bloque (0,0) par -> azul 40 */
    const unsigned char *p = a + (2 * TEST_JPEG_W + 2) * 3;
    CHECK(px_is(p, 8, 10, 40, 30));

    /* Dimensiones inconsistentes, basura y truncado: error, sin fallar */
    WebcamFrame bad = f1; bad.width = 32;
    CHECK(webcam_convert_frame(&bad, 0, WEBCAM_FMT_RGB24, a, n) == WEBCAM_ERR_FORMAT);
    unsigned char junk[64]; memset(junk, 0xAB, sizeof junk);
    WebcamFrame g = { junk, TEST_JPEG_W, TEST_JPEG_H, 64, WEBCAM_FMT_MJPEG, 0 };
    CHECK(webcam_convert_frame(&g, 0, WEBCAM_FMT_RGB24, a, n) != 0);
    WebcamFrame t = f2; t.size = 40;
    CHECK(webcam_convert_frame(&t, 0, WEBCAM_FMT_RGB24, a, n) != 0);
    free(a); free(b);
}

int main(void) {
    test_info();
    test_enum_caps();
    test_capture_native();
    test_soft_conversion();
    test_negotiation();
    test_params();
    test_disconnect();
    test_invalid();
    test_negative_stride();
    test_uyvy_and_pack();
    test_mjpeg();
    printf("\n%d comprobaciones, %d fallos\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
