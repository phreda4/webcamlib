// ============================================================================
// demo_app - lista camaras, negocia el mejor formato, captura y guarda frame0.ppm
// ============================================================================
#include "webcam.h"
#include <stdio.h>
#include <stdlib.h>

static int save_ppm(const char *path, const WebcamFrame *f, int stride) {
    size_t n = webcam_convert_size(f->width, f->height, WEBCAM_FMT_RGB24);
    unsigned char *rgb = (unsigned char*)malloc(n);
    if (!rgb) return WEBCAM_ERR_NOMEM;

    int rc = webcam_convert_frame(f, stride, WEBCAM_FMT_RGB24, rgb, n);   /* YUYV/NV12/MJPEG -> RGB */
    if (rc == WEBCAM_OK) {
        FILE *fp = fopen(path, "wb");
        if (fp) {
            fprintf(fp, "P6\n%d %d\n255\n", f->width, f->height);
            fwrite(rgb, 1, n, fp);
            fclose(fp);
        } else rc = WEBCAM_ERR_IO;
    }
    free(rgb);
    return rc;
}

int main(void) {
    printf("webcam %s (API %d)\n", webcam_version_string(), webcam_api_version());

    int count = 0;
    WebcamInfo *list = webcam_list_devices(&count);
    printf("Camaras encontradas: %d\n", count);
    if (count == 0) return 1;
    for (int i = 0; i < count; i++) printf("  [%d] %s (%s)\n", list[i].index, list[i].name, list[i].path);
    int idx = list[0].index;
    webcam_free_list(list);

    /* Elegir el mejor modo cercano a 1280x720 */
    int w = 640, h = 480;
    WebcamPixelFormat fmt = WEBCAM_FMT_YUYV;
    WebcamCapabilities *caps = webcam_query_capabilities(idx);
    if (caps) {
        WebcamFormatInfo *best = webcam_find_best_format(caps, 1280, 720, WEBCAM_FMT_YUYV);
        if (best) { w = best->width; h = best->height; fmt = best->format; }
        printf("Modo elegido: %dx%d formato %d (%d modos disponibles)\n", w, h, (int)fmt, caps->format_count);
        webcam_free_capabilities(caps);
    }

    Webcam *cam = webcam_open(w, h, idx, fmt);
    if (!cam) {
        fprintf(stderr, "No se pudo abrir: %s\n", webcam_strerror(webcam_last_error()));
        return 1;
    }
    printf("Camara abierta: %dx%d, formato %d\n", webcam_get_actual_width(cam),
           webcam_get_actual_height(cam), (int)webcam_get_format(cam));

    int saved = 0;
    for (int i = 0; i < 10; i++) {
        WebcamFrame frame;
        int rc = webcam_capture(cam, &frame);

        if (rc == WEBCAM_ERR_DISCONNECTED) {            /* cable desconectado: reintentar */
            fprintf(stderr, "Camara desconectada, reabriendo...\n");
            if (webcam_reopen(cam) != WEBCAM_OK) break;
            continue;
        }
        if (rc != WEBCAM_OK) {
            fprintf(stderr, "Error de captura: %s\n", webcam_strerror(rc));
            continue;
        }
        printf("Frame %d: %d bytes, stride %d, t=%llu ms\n", i, frame.size, webcam_get_stride(cam),
               (unsigned long long)frame.timestamp_ms);
        if (!saved && save_ppm("frame0.ppm", &frame, webcam_get_stride(cam)) == WEBCAM_OK) { saved = 1; puts("  -> frame0.ppm"); }
        webcam_release_frame(cam);   /* devolver el buffer al driver */
    }

    webcam_close(cam);
    return 0;
}
