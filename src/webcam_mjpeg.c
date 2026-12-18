// ============================================================================
// webcam_mjpeg.c - Decodificacion MJPEG -> RGBA (usa stb_image, dominio publico)
// ============================================================================
#include "webcam_internal.h"
#include <stdlib.h>
#include <string.h>

#ifdef WEBCAM_ENABLE_MJPEG_DECODE

#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb/stb_image.h"
#include "webcam_mjpeg_dht.h"

/* 1 si, antes de SOS, aparece un segmento DHT (0xFFC4). */
static int has_dht(const unsigned char *d, size_t n) {
    size_t i = 2;
    while (i + 4 <= n) {
        if (d[i] != 0xFF) return 0;
        unsigned char m = d[i + 1];
        if (m == 0xFF) { i++; continue; }
        if (m == 0xC4) return 1;
        if (m == 0xDA || m == 0xD9) return 0;                              /* SOS / EOI */
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD8)) { i += 2; continue; }   /* sin longitud */
        size_t len = ((size_t)d[i + 2] << 8) | d[i + 3];
        if (len < 2) return 0;
        i += 2 + len;
    }
    return 0;
}

int webcam_internal_has_mjpeg(void) { return 1; }

unsigned char* webcam_internal_mjpeg_to_rgba(const unsigned char *data, size_t size,
                                             int *w, int *h) {
    if (!data || size < 4 || size > 0x7FFFFFFF || data[0] != 0xFF || data[1] != 0xD8) return NULL;

    /* stb_image NO trae tablas Huffman por defecto: ante un JPEG sin DHT devuelve una imagen
     * gris sin reportar error. Muchas webcams emiten MJPEG "abreviado" (sin DHT), asi que se
     * inyectan las tablas estandar justo despues de SOI. Cubierto en tests/test_main.c. */
    int comp = 0;
    unsigned char *px;

    if (has_dht(data, size)) {
        px = stbi_load_from_memory(data, (int)size, w, h, &comp, 4);
    } else {
        size_t n = size + sizeof(webcam_std_dht);
        unsigned char *tmp = (unsigned char*)malloc(n);
        if (!tmp) return NULL;
        memcpy(tmp, data, 2);
        memcpy(tmp + 2, webcam_std_dht, sizeof(webcam_std_dht));
        memcpy(tmp + 2 + sizeof(webcam_std_dht), data + 2, size - 2);
        px = stbi_load_from_memory(tmp, (int)n, w, h, &comp, 4);
        free(tmp);
    }
    if (!px) return NULL;

    /* stb usa su propio allocator (malloc por defecto): se libera con free() */
    return px;
}

#else  /* sin decodificador */

int webcam_internal_has_mjpeg(void) { return 0; }
unsigned char* webcam_internal_mjpeg_to_rgba(const unsigned char *d, size_t s, int *w, int *h) {
    (void)d; (void)s; (void)w; (void)h;
    return NULL;
}

#endif
