# webcamlib

Libreria C para capturar video de webcams con **zero-copy**, en **Linux (V4L2)** y **Windows (Media Foundation)**,
con una API unica y chica. Se compila como `libwebcam.so` / `webcam.dll`.

- Enumeracion de camaras, consulta de modos (formato, resolucion, fps) y seleccion automatica del mejor.
- Captura zero-copy: el puntero del frame apunta al buffer del driver.
- Conversion por software a RGB24 / RGB32 / BGR24 / BGR32 (desde YUYV, I420, NV12 y MJPEG).
- Controles (brillo, contraste, exposicion, foco, zoom, ganancia, balance de blancos...) con rangos y valores normalizados.
- Recuperacion ante desconexion (`webcam_reopen`) y codigos de error uniformes.
- Tests sin hardware (backend simulado), CI y binarios para Linux x64/arm64 y Windows x64/arm64.

## Compilar

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release          # tests con backend simulado
cmake --install build --config Release --prefix dist
```

| Opcion CMake                  | Defecto | Descripcion                                         |
|-------------------------------|---------|-----------------------------------------------------|
| `WEBCAM_BUILD_EXAMPLES`       | ON      | Compila `demo_app`                                  |
| `WEBCAM_BUILD_TESTS`          | ON      | Compila y registra los tests                        |
| `WEBCAM_ENABLE_MJPEG_DECODE`  | ON      | Incluye el decodificador MJPEG (`stb_image`)        |
| `WEBCAM_WARNINGS_AS_ERRORS`   | OFF     | `-Werror` / `/WX`                                   |
| `WEBCAM_SANITIZE`             | OFF     | Tests con ASan + UBSan (GCC/Clang)                  |

Requisitos: CMake >= 3.15 y un compilador C (en Windows tambien C++17; MSVC o MinGW).
En Linux solo se usan los headers del kernel (`linux/videodev2.h`); no hay dependencias externas.

### Binarios precompilados (GitHub Actions)

El workflow `.github/workflows/build.yml` compila y prueba en cada push/PR y publica artefactos
`webcam-linux-x64`, `webcam-linux-arm64`, `webcam-windows-x64` y `webcam-windows-arm64`.
Para publicar un release con los zips y `SHA256SUMS.txt`:

```bash
git tag v2.0.0 && git push --tags
```

## Uso rapido

```c
#include "webcam.h"

Webcam *cam = webcam_open(1280, 720, 0, WEBCAM_FMT_RGB24);
if (!cam) { fprintf(stderr, "%s\n", webcam_strerror(webcam_last_error())); return 1; }

WebcamFrame f;
for (int i = 0; i < 100; i++) {
    int rc = webcam_capture(cam, &f);
    if (rc == WEBCAM_ERR_DISCONNECTED) { webcam_reopen(cam); continue; }
    if (rc != WEBCAM_OK) continue;

    /* fila y = f.data + y * f.stride ;  f.format indica el orden de bytes */
    process(f.data, f.width, f.height, f.stride);

    webcam_release_frame(cam);      /* devuelve el buffer al driver */
}
webcam_close(cam);
```

Ejemplo completo en [`examples/main.c`](examples/main.c): lista camaras, elige el mejor modo, captura y guarda `frame0.ppm`.

### Elegir el mejor modo

```c
WebcamCapabilities *caps = webcam_query_capabilities(device_index);
WebcamFormatInfo *best = webcam_find_best_format(caps, 1280, 720, WEBCAM_FMT_YUYV);
/* Prioridad: formato exacto > resolucion mas cercana > fps >= 30 mas cercano a 30 */
Webcam *cam = webcam_open(best->width, best->height, device_index, best->format);
webcam_free_capabilities(caps);   /* `best` apunta dentro de caps */
```

### Controles

```c
WebcamParamRange r;
if (webcam_get_parameter_range(cam, WEBCAM_PARAM_BRIGHTNESS, &r) == WEBCAM_OK)
    printf("brillo: %ld..%ld (paso %ld, defecto %ld)\n", r.min, r.max, r.step, r.def);

webcam_set_parameter_normalized(cam, WEBCAM_PARAM_BRIGHTNESS, 0.5);  /* portable: 0.0 .. 1.0 */
webcam_set_auto(cam, WEBCAM_PARAM_EXPOSURE, 1);                      /* modo automatico */
```

Las unidades "crudas" difieren entre plataformas (p. ej. exposicion: 100 us en V4L2, log2 segundos en
DirectShow): para codigo portable use las funciones `*_normalized`.
`webcam_set_parameter` desactiva el modo automatico del control antes de escribir el valor.

## Formatos de pixel

Orden de bytes **en memoria**, identico en ambas plataformas:

| Formato               | Descripcion                                      | Zero-copy                          |
|-----------------------|--------------------------------------------------|------------------------------------|
| `WEBCAM_FMT_YUYV`     | Y0 U Y1 V (4:2:2 empaquetado)                    | si (Linux y Windows)               |
| `WEBCAM_FMT_NV12`     | plano Y + plano UV intercalado                   | si                                 |
| `WEBCAM_FMT_YUV420`   | I420: planos Y, U, V                             | si (segun camara)                  |
| `WEBCAM_FMT_MJPEG`    | JPEG comprimido por frame                        | si                                 |
| `WEBCAM_FMT_BGR24` / `BGR32` | B,G,R / B,G,R,A                           | solo si el origen es nativo (Windows) |
| `WEBCAM_FMT_RGB24` / `RGB32` | R,G,B / R,G,B,A (A = 255)                 | solo si el origen es nativo (Linux, RGB24) |

La mayoria de las webcams solo entregan YUYV y/o MJPEG. Si pide un formato RGB/BGR que la camara no
produce, la libreria negocia YUYV/MJPEG/NV12 y convierte **por software** a un buffer interno
(`webcam_get_format()` devuelve lo que realmente recibe). Para maxima velocidad pida el formato
nativo y procese YUV directamente, o convierta fuera del hilo de captura con `webcam_convert_frame`.

- **MJPEG**: se decodifica con `stb_image`; se inyectan las tablas Huffman estandar cuando la camara las omite.
- **Stride**: `frame.stride` es con signo. Si es negativo (imagen bottom-up) `data` apunta a la fila
  superior de la imagen y las filas siguientes estan en direcciones menores.
- **Planares** (`YUV420`, `NV12`): el plano de croma empieza en `data + |stride| * height`.
- **Timestamps**: milisegundos de un reloj monotonico; el origen no esta definido.

## Manejo de errores

Las funciones `int` devuelven `WEBCAM_OK` (0) o un codigo negativo del enum `WebcamError`.
Las que devuelven puntero devuelven `NULL` y dejan la causa en `webcam_last_error()` (por hilo).
`webcam_strerror(code)` da un texto legible.

| Codigo                       | Significado                                         |
|------------------------------|-----------------------------------------------------|
| `WEBCAM_ERR_TIMEOUT`         | `webcam_capture` no recibio frame a tiempo          |
| `WEBCAM_ERR_DISCONNECTED`    | camara desconectada -> `webcam_reopen()`            |
| `WEBCAM_ERR_BUSY`            | en uso por otra aplicacion                          |
| `WEBCAM_ERR_NO_DEVICE`       | indice inexistente / sin permisos                   |
| `WEBCAM_ERR_FORMAT`          | no se pudo negociar un formato utilizable           |
| `WEBCAM_ERR_UNSUPPORTED`     | control, formato o funcion no soportada             |
| `WEBCAM_ERR_INVALID_ARG`, `NOMEM`, `IO`, `GENERIC` | ver `webcam.h`                  |

## Referencia de la API

| Funcion | Descripcion |
|---|---|
| `webcam_list_devices` / `webcam_free_list` | Enumera camaras (`index`, `name`, `path`) |
| `webcam_query_capabilities` / `webcam_free_capabilities` | Modos disponibles |
| `webcam_find_best_format` | Mejor modo para una preferencia |
| `webcam_open` / `webcam_close` / `webcam_reopen` | Ciclo de vida |
| `webcam_capture` / `webcam_release_frame` | Captura zero-copy |
| `webcam_set_timeout` | Timeout de captura (defecto 2000 ms) |
| `webcam_get_actual_width/height`, `webcam_get_format` | Modo realmente negociado |
| `webcam_get_parameter_ex`, `webcam_get_parameter_range`, `webcam_set_parameter`, `webcam_set_auto` | Controles |
| `webcam_get/set_parameter_normalized` | Controles en 0.0 .. 1.0 |
| `webcam_convert_size`, `webcam_convert_frame` | Conversion por software |
| `webcam_last_error`, `webcam_strerror`, `webcam_version_string`, `webcam_api_version` | Utilidades |

`webcam_get_parameter` (valor directo) se mantiene por compatibilidad, pero devuelve `-1` ante error y
`-1` tambien puede ser un valor valido: prefiera `webcam_get_parameter_ex`.

## Notas por plataforma

**Linux**: los indices son los de `/dev/videoN`. El usuario necesita acceso al nodo (grupo `video`).
Se usan buffers `mmap` (4) y `poll`; `webcam_capture` libera automaticamente el frame anterior.

**Windows**: los indices son posiciones de enumeracion de Media Foundation. El `SourceReader` se abre con
video processing habilitado, asi que puede entregar BGR32/NV12/YUY2 aunque la camara solo ofrezca MJPEG.
`webcam_query_capabilities` lista los modos **nativos** de la camara. `ReadSample` es bloqueante: el
timeout de `webcam_set_timeout` solo acota los reintentos ante samples vacios.

## Tests

`ctest` ejecuta `tests/test_main.c` contra un backend simulado (`src/webcam_fake.c`, patron de 4 colores):
negociacion de formato, conversion de todos los formatos, stride negativo, MJPEG con y sin DHT, controles,
desconexion/reapertura y argumentos invalidos. Los tests con hardware real deben hacerse a mano con `demo_app`.

## Licencia

El repositorio no declara licencia: agregue un archivo `LICENSE`. `third_party/stb/stb_image.h`
es de dominio publico / MIT (ver el final del archivo).
