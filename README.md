# webcamlib

Libreria C para capturar video de webcams con **zero-copy**, en **Linux (V4L2)**, **Windows (Media Foundation)** y
**macOS (AVFoundation)**, con una API unica y chica. Se compila como `libwebcam.so` / `webcam.dll` / `libwebcam.dylib`.

- Enumeracion de camaras, consulta de modos (formato, resolucion, fps) y seleccion automatica del mejor.
- Captura zero-copy: el puntero del frame apunta al buffer del driver.
- Conversion por software a RGB24 / RGB32 / BGR24 / BGR32 (desde YUYV, I420, NV12 y, opcionalmente, MJPEG).
- Controles (brillo, contraste, exposicion, foco, zoom, ganancia, balance de blancos...) con rangos y valores normalizados.
- Recuperacion ante desconexion (`webcam_reopen`) y codigos de error uniformes.
- Tests sin hardware (backend simulado), CI y binarios para Linux x64/arm64, Windows x64/arm64 y macOS universal.

## Compatibilidad con la libreria original (reemplazo directo)

La version 1.1.0 es **aditiva**: un binding existente (por ejemplo `webcam.r3` de r3forth) funciona sin cambios.

- `WebcamFrame` mide **32 bytes**, igual que antes (los bindings reservan ese espacio; agregarle campos
  corrompe la memoria que sigue). El stride se obtiene con `webcam_get_stride()`.
- Mismos nombres, firmas y valores de enum. Se siguen exportando los 16 simbolos de la original
  (incluido `webcam_calc_frame_size`); `tools/check_exports.sh` lo verifica en CI.
- `webcam_query_capabilities()` lista solo los formatos originales (RGB24, RGB32, YUYV, YUV420, MJPEG).
  Para ver tambien NV12 / BGR24 / BGR32 usar `webcam_query_capabilities_ex(i, WEBCAM_CAPS_EXTENDED)`.
- En Windows, `WEBCAM_FMT_RGB24/RGB32` conservan el orden nativo de Media Foundation (**B,G,R**), como antes
  (opcion `WEBCAM_LEGACY_WIN_RGB`). Para un orden igual en ambas plataformas pedir `BGR24/BGR32`
  o convertir con `webcam_convert_frame`.
- `data` apunta a la primera fila **en memoria**, tambien en imagenes bottom-up.
- `tests/test_abi_v1.c` incluye la cabecera original y simula la memoria de un binding (con canarios):
  cualquier cambio de layout rompe el test.

## Compilar

```bash
cmake -S . -B build                      # MinSizeRel por defecto (pequeno, sin simbolos)
cmake --build build --config MinSizeRel
ctest --test-dir build -C MinSizeRel     # tests + compatibilidad ABI con la v1 original
cmake --install build --config MinSizeRel --prefix dist
```

| Opcion CMake                  | Defecto | Descripcion                                                              |
|-------------------------------|---------|--------------------------------------------------------------------------|
| `WEBCAM_ENABLE_MJPEG_DECODE`  | OFF     | Decodificador MJPEG (`stb_image`), aprox. +17 KB                         |
| `WEBCAM_OPTIMIZE_SIZE`        | ON      | `gc-sections`, `/OPT:REF,ICF`, `-ffunction-sections`                     |
| `WEBCAM_STRIP`                | ON      | Quita simbolos en configs no-Debug (GCC/Clang/MinGW)                     |
| `WEBCAM_STATIC_CRT`           | OFF     | MSVC: `/MT`. OFF = `/MD`, como la libreria original (DLL mucho mas chica) |
| `WEBCAM_LEGACY_WIN_RGB`       | ON      | Windows: RGB24/RGB32 en orden B,G,R como la original                     |
| `WEBCAM_BUILD_EXAMPLES`       | ON      | Compila `demo_app`                                                       |
| `WEBCAM_BUILD_TESTS`          | ON      | Compila y registra los tests                                             |
| `WEBCAM_WARNINGS_AS_ERRORS`   | OFF     | `-Werror` / `/WX`                                                        |
| `WEBCAM_SANITIZE`             | OFF     | Tests con ASan + UBSan (GCC/Clang)                                       |

Requisitos: CMake >= 3.16 y un compilador C (en Windows tambien C++17, MSVC o MinGW; en macOS, Xcode o las
Command Line Tools para Objective-C). En Linux solo se usan los headers del kernel (`linux/videodev2.h`);
no hay dependencias externas (tampoco `libm`). En macOS se enlazan los frameworks del sistema
(`AVFoundation`, `CoreMedia`, `CoreVideo`, `Foundation`); version minima 10.15
(`-DCMAKE_OSX_DEPLOYMENT_TARGET=...`). Para un binario universal: `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`.

### Tamano

Medido en Linux x64 con GCC, `-Os`, `strip` y `--gc-sections`: original 18.6 KB, esta version **26.9 KB**
(sin MJPEG) y 43 KB con el decodificador MJPEG. La diferencia de ~8 KB son las funciones nuevas
(conversion YUV, rangos de controles, codigos de error, reapertura). Lo que mas pesa es, por orden:
el decodificador MJPEG (por eso es opcional), el CRT estatico de MSVC (`WEBCAM_STATIC_CRT`, apagado por
defecto) y compilar con `-O3` sin `strip`.

### Binarios precompilados (GitHub Actions)

El workflow `.github/workflows/build.yml` compila y prueba en cada push/PR y publica artefactos
`webcam-linux-x64`, `webcam-linux-arm64`, `webcam-windows-x64`, `webcam-windows-arm64` y `webcam-macos-universal`.
Cada zip trae la variante **lite** (reemplazo directo, en la raiz) y la variante **con MJPEG** en `mjpeg/`.
En Linux se entrega el archivo real `libwebcam.so` y en macOS `libwebcam.dylib` (sin symlinks, firmado ad-hoc).
La pata de macOS esta marcada como **experimental** en el workflow (ver "macOS"). Para publicar un release:

```bash
git tag v1.1.0 && git push --tags
```

## Uso rapido

```c
#include "webcam.h"

Webcam *cam = webcam_open(1280, 720, 0, WEBCAM_FMT_YUYV);
if (!cam) { fprintf(stderr, "%s\n", webcam_strerror(webcam_last_error())); return 1; }

WebcamFrame f;
for (int i = 0; i < 100; i++) {
    int rc = webcam_capture(cam, &f);
    if (rc == WEBCAM_ERR_DISCONNECTED) { webcam_reopen(cam); continue; }
    if (rc != WEBCAM_OK) continue;

    process(f.data, f.width, f.height, webcam_get_stride(cam));
    webcam_release_frame(cam);      /* devuelve el buffer al driver */
}
webcam_close(cam);
```

Ejemplo completo en [`examples/main.c`](examples/main.c): lista camaras, elige el mejor modo, captura y guarda `frame0.ppm`.

### Elegir el mejor modo

```c
WebcamCapabilities *caps = webcam_query_capabilities_ex(device_index, WEBCAM_CAPS_EXTENDED);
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
Nota: `WebcamParamRange` y `long` miden distinto en Linux x64 (8 bytes) y Windows x64 (4 bytes).

## Formatos de pixel

Orden de bytes **en memoria**:

| Formato                      | Descripcion                          | Zero-copy                              |
|------------------------------|--------------------------------------|----------------------------------------|
| `WEBCAM_FMT_YUYV`            | Y0 U Y1 V (4:2:2 empaquetado)        | si (Linux y Windows)                   |
| `WEBCAM_FMT_UYVY`            | U Y0 V Y1 (nativo de las camaras en macOS) | si                               |
| `WEBCAM_FMT_NV12`            | plano Y + plano UV intercalado       | si (Linux/Windows); copia en macOS     |
| `WEBCAM_FMT_YUV420`          | I420: planos Y, U, V                 | si (segun camara)                      |
| `WEBCAM_FMT_MJPEG`           | JPEG comprimido por frame            | si                                     |
| `WEBCAM_FMT_BGR24` / `BGR32` | B,G,R / B,G,R,A                      | si en Windows; por conversion en Linux |
| `WEBCAM_FMT_RGB24` / `RGB32` | **Linux** R,G,B / R,G,B,A (A=255); **Windows** B,G,R / B,G,R,X (orden de la original) | segun camara, si no por conversion |

La mayoria de las webcams solo entregan YUYV y/o MJPEG. Si pide un formato RGB/BGR que la camara no
produce, la libreria negocia YUYV/NV12 (o MJPEG si esta habilitado) y convierte **por software** a un buffer
interno (`webcam_get_format()` devuelve lo que realmente recibe). Para maxima velocidad pida el formato
nativo y procese YUV directamente.

- **MJPEG**: requiere `WEBCAM_ENABLE_MJPEG_DECODE=ON`. Se decodifica con `stb_image` (que no trae tablas
  Huffman por defecto: se inyectan las estandar cuando la camara las omite).
- **Stride**: `webcam_get_stride()` devuelve el stride con signo del ultimo frame. Positivo: filas de arriba
  hacia abajo (`fila r = data + r*stride`). Negativo: imagen bottom-up (DIB); `data` sigue siendo la primera
  fila en memoria, que es la inferior (`fila r = data + (height-1-r)*|stride|`).
- **Planares** (`YUV420`, `NV12`): el plano de croma empieza en `data + stride * height`.
- **Timestamps**: milisegundos de un reloj monotonico; el origen no esta definido.
- **`webcam_convert_frame`** convierte siempre a un orden canonico (`RGB24` = R,G,B). Los frames
  `RGB24/RGB32` que entrega Windows (B,G,R) deben pasarse como `BGR24/BGR32`.

## Manejo de errores

Las funciones `int` devuelven `WEBCAM_OK` (0) o un codigo negativo del enum `WebcamError`
(`-1` y `-2` conservan su significado original). Las que devuelven puntero devuelven `NULL` y dejan la
causa en `webcam_last_error()` (por hilo). `webcam_strerror(code)` da un texto legible.

| Codigo                       | Significado                                         |
|------------------------------|-----------------------------------------------------|
| `WEBCAM_ERR_TIMEOUT`         | `webcam_capture` no recibio frame a tiempo          |
| `WEBCAM_ERR_DISCONNECTED`    | camara desconectada -> `webcam_reopen()`            |
| `WEBCAM_ERR_BUSY`            | en uso por otra aplicacion                          |
| `WEBCAM_ERR_NO_DEVICE`       | indice inexistente / sin permisos                   |
| `WEBCAM_ERR_PERMISSION`      | macOS: acceso a la camara denegado                  |
| `WEBCAM_ERR_FORMAT`          | no se pudo negociar un formato utilizable           |
| `WEBCAM_ERR_UNSUPPORTED`     | control, formato o funcion no soportada             |
| `WEBCAM_ERR_INVALID_ARG`, `NOMEM`, `IO`, `GENERIC` | ver `webcam.h`                  |

## Referencia de la API

| Funcion | Descripcion |
|---|---|
| `webcam_list_devices` / `webcam_free_list` | Enumera camaras (`index`, `name`, `path`) |
| `webcam_query_capabilities` / `_ex` / `webcam_free_capabilities` | Modos disponibles (original / extendido) |
| `webcam_find_best_format` | Mejor modo para una preferencia |
| `webcam_open` / `webcam_close` / `webcam_reopen` | Ciclo de vida |
| `webcam_capture` / `webcam_release_frame` | Captura zero-copy |
| `webcam_set_timeout` | Timeout de captura (defecto 2000 ms) |
| `webcam_get_actual_width/height`, `webcam_get_format`, `webcam_get_stride` | Modo realmente negociado |
| `webcam_get_parameter_ex`, `webcam_get_parameter_range`, `webcam_set_parameter`, `webcam_set_auto` | Controles |
| `webcam_get/set_parameter_normalized` | Controles en 0.0 .. 1.0 |
| `webcam_convert_size`, `webcam_convert_frame`, `webcam_calc_frame_size` | Conversion / tamanos |
| `webcam_last_error`, `webcam_strerror`, `webcam_version_string`, `webcam_api_version` | Utilidades |

`webcam_get_parameter` (valor directo) se mantiene por compatibilidad, pero devuelve `-1` ante error y
`-1` tambien puede ser un valor valido: prefiera `webcam_get_parameter_ex`.

## Notas por plataforma

**Linux**: los indices son los de `/dev/videoN`. El usuario necesita acceso al nodo (grupo `video`).
Se usan buffers `mmap` (4) y `poll`; `webcam_capture` libera automaticamente el frame anterior.

**Windows**: los indices son posiciones de enumeracion de Media Foundation. El `SourceReader` se abre con
video processing habilitado, asi que puede entregar RGB32/NV12/YUY2 aunque la camara solo ofrezca MJPEG.
`webcam_query_capabilities` lista los modos **nativos** de la camara. `ReadSample` es bloqueante: el
timeout de `webcam_set_timeout` solo acota los reintentos ante samples vacios.

**macOS** (`src/webcam_mac.m`, AVFoundation; version minima 10.15)

- **Permiso de camara**: la primera vez, `webcam_open` dispara el dialogo del sistema y espera la respuesta; si se
  deniega devuelve `WEBCAM_ERR_PERMISSION` (cambiarlo en *Ajustes > Privacidad y seguridad > Camara*). Un programa
  de terminal usa el permiso de la app de terminal; una app empaquetada (`.app`) necesita `NSCameraUsageDescription`
  en su `Info.plist`.
- **Formatos**: `YUYV`, `UYVY`, `NV12`, `BGR32` y, por conversion por software, `RGB24/RGB32/BGR24`.
  AVFoundation convierte el formato de pixel, asi que cualquier resolucion de la camara se puede pedir en cualquiera
  de ellos. Si la camara solo ofrece UYVY (lo habitual) y se pide `YUYV`, se intercambian los bytes (copia).
  `NV12` se copia a un buffer contiguo (los planos de un `CVPixelBuffer` no lo son). `YUV420` (I420) y `MJPEG`
  devuelven error: AVFoundation entrega el MJPEG ya decodificado.
- `RGB24/RGB32` son siempre R,G,B[,A] (no hay "legado" en macOS).
- **Controles**: AVFoundation no expone brillo, contraste, exposicion, etc. de camaras UVC; esas funciones
  devuelven `WEBCAM_ERR_UNSUPPORTED` (`webcam_get_parameter` devuelve -1). Haria falta IOKit/UVC.
- **Indices**: posicion en la lista de dispositivos (camara integrada, USB, Continuity Camera). `path` = `uniqueID`.
- **Frames con relleno**: si el `bytesPerRow` del driver tiene padding, el frame se compacta a `stride = ancho*bytes`
  (en vez de zero-copy) para no romper bindings que asumen filas contiguas.
- **Cargar la libreria**: usar la ruta a `libwebcam.dylib`. Si se descarga con el navegador, macOS le pone la marca de
  cuarentena: `xattr -d com.apple.quarantine libwebcam.dylib`.
- **Estado**: escrito sin acceso a un Mac ni al SDK de Apple. Se compila para arm64 y x86_64 contra headers simulados
  (sintaxis y ARC) y su logica de pixeles esta cubierta por tests en Linux, pero **no se ha ejecutado con una camara
  real**; el primer run de la pata macOS del workflow es la prueba de fuego.

## Tests

`ctest` (tambien en macOS) ejecuta contra un backend simulado (`src/webcam_fake.c`, patron de 4 colores):
`tests/test_main.c` (negociacion de formato, conversion de todos los formatos, stride negativo, MJPEG,
controles, desconexion/reapertura, argumentos invalidos), `tests/test_abi_v1.c` (compatibilidad binaria con
la libreria original) y, en Linux, la verificacion de simbolos exportados. Las pruebas con hardware real
deben hacerse a mano con `demo_app`.

## Licencia

El repositorio no declara licencia: agregue un archivo `LICENSE`. `third_party/stb/stb_image.h`
es de dominio publico / MIT (ver el final del archivo).
