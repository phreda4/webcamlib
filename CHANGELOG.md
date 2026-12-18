# Changelog

## 1.2.2

### Limpieza de la distribucion
- Se eliminan del repositorio `tests/`, `examples/`, el backend simulado (`src/webcam_fake.*`) y
  `tools/gen_mjpeg_data.py`: el repositorio contiene solo la libreria.
- CMake: se quitan las opciones `WEBCAM_BUILD_EXAMPLES`, `WEBCAM_BUILD_TESTS` y `WEBCAM_SANITIZE`.
- Se elimina un archivo `a.out` vacio que se habia colado en el paquete anterior; `.gitignore` ahora lo ignora.
- Se conservan `abi/exports_v1.txt` y `tools/check_exports.sh` para verificar a mano que la libreria siga
  exportando los simbolos de la v1 original.

## 1.2.1

### Corregido (macOS)
- Error de compilacion con el SDK real: `AVErrorDeviceAlreadyInUseByAnotherApplication` no existe, el nombre es
  `AVErrorDeviceInUseByAnotherApplication`.
- Error de compilacion: `AVCaptureSessionPresetInputPriority` no esta disponible en macOS. El formato activo se fija
  con el dispositivo bloqueado y se desbloquea **despues** de `startRunning`, para que la sesion no lo restablezca.

### Cambiado (build y CI)
- `WEBCAM_ENABLE_MJPEG_DECODE` pasa a **ON** por defecto; el CI ya no genera la variante sin MJPEG.
- `WEBCAM_BUILD_TESTS` y `WEBCAM_BUILD_EXAMPLES` pasan a **OFF** por defecto; el pipeline solo compila las librerias
  (los tests siguen en `tests/`, ejecutables a mano).
- Release: el workflow publica un unico release `latest` y borra los anteriores (y sus tags) en cada push a la rama
  principal, en lugar de crear un release por tag.

## 1.2.0

### Agregado: soporte para macOS (AVFoundation)
- Nuevo backend `src/webcam_mac.m`: enumeracion, capacidades, captura zero-copy (YUYV/UYVY/BGR32 nativos),
  NV12 por copia, RGB24/RGB32/BGR24 por conversion, `webcam_reopen`, deteccion de desconexion y timeout real.
- `libwebcam.dylib` universal (arm64 + x86_64), version minima macOS 10.15. CMake requiere 3.16 (lenguaje OBJC).
- Pide el permiso de camara al abrir; nuevo error `WEBCAM_ERR_PERMISSION` (-11).
- Nuevo formato `WEBCAM_FMT_UYVY` (8) con conversion a RGB/BGR; helpers `webcam_internal_uyvy_to_yuyv` y
  `webcam_internal_pack_nv12` cubiertos por tests en Linux.
- Limitaciones: sin controles de imagen (brillo, contraste, ...), sin I420 ni MJPEG.
- Cambios aditivos: el ABI de la v1 original se mantiene; `tools/check_exports.sh` tambien verifica `libwebcam.dylib`.
- CI: pata `macos-universal` marcada como experimental hasta que se valide en un Mac real.

## 1.1.0

Reemplazo directo de la libreria original: **todos los cambios son aditivos** (ABI compatible).
Esta version sustituye al borrador "2.0.0", que rompia el ABI (ver "Lecciones").

### Compatibilidad (garantizada por tests)
- `WebcamFrame` sigue midiendo 32 bytes; `webcam_get_stride()` entrega el stride aparte.
- Se conservan los 16 simbolos exportados de la original (incluido `webcam_calc_frame_size`).
- `webcam_query_capabilities()` lista solo los formatos 0..4 de la original; `webcam_query_capabilities_ex`
  con `WEBCAM_CAPS_EXTENDED` agrega NV12 / BGR24 / BGR32 y resoluciones tipicas en rangos continuos.
- Windows: `RGB24/RGB32` conservan el orden nativo B,G,R (`WEBCAM_LEGACY_WIN_RGB`, ON por defecto).
- `data` apunta a la primera fila en memoria tambien en imagenes bottom-up (como la original).
- `tests/test_abi_v1.c`: incluye la cabecera original y simula el layout de memoria de un binding.

### Tamano
- Build por defecto `MinSizeRel`, `-ffunction-sections` + `--gc-sections` + `strip` (Linux/MinGW),
  `/Gy /Gw /OPT:REF /OPT:ICF` (MSVC); sin dependencia de `libm`.
- El decodificador MJPEG (`stb_image`) pasa a ser opcional (`WEBCAM_ENABLE_MJPEG_DECODE`, OFF por defecto).
- CRT estatico de MSVC opcional (`WEBCAM_STATIC_CRT`, OFF por defecto: vuelve a `/MD` como la original).
- El CI publica dos variantes por plataforma: lite (raiz) y `mjpeg/`.

### Corregido
- Linux: el formato negociado por `S_FMT` ya no se ignora; se informa el real (`webcam_get_format`).
- Linux: `EINTR`/`EAGAIN` manejados; `poll` en vez de `select`; frames corruptos o truncados se descartan.
- Linux: `REQBUFS` podia devolver mas buffers que el arreglo interno (desbordamiento).
- Linux: el maximo de fps arrancaba en 30, por lo que camaras de 15 fps reportaban 30; redondeo de fps corregido.
- Linux: exposicion automatica usaba `V4L2_EXPOSURE_AUTO`, rechazado por `uvcvideo`; ahora prueba `APERTURE_PRIORITY` primero.
- Linux: la enumeracion ya no tiene limite de 20 dispositivos y filtra nodos de metadata / sin formatos utilizables.
- Windows: se inicializa COM (`CoInitializeEx`) de forma balanceada en cada llamada.
- Windows: `ReadSample` trata samples vacios (`STREAMTICK`) y `ENDOFSTREAM`; el timestamp sale del sample.
- Windows: `webcam_set_auto(..., 0)` ya no fuerza el valor del control a 0.
- Windows: conversion UTF-8 de nombres sin riesgo de cadena sin terminador ni cortes en medio de un caracter.
- `webcam_find_best_format`: criterio lexicografico (formato > resolucion > fps >= 30).
- CMake: `BUILDING_DLL` solo se define para la DLL (antes tambien para el ejecutable de ejemplo).
- Ejemplo: usaba una funcion inexistente y hacia `free()` sobre un buffer del driver.

### Agregado
- Conversion por software (`webcam_convert_frame`): YUYV, I420, NV12, MJPEG, RGB/BGR -> RGB24/RGB32/BGR24/BGR32.
- Si la camara no entrega RGB/BGR nativo, la libreria negocia YUYV/NV12 (o MJPEG) y convierte sola.
- `webcam_reopen` y `WEBCAM_ERR_DISCONNECTED`; `webcam_last_error`, `webcam_strerror`, `webcam_version_string`,
  `webcam_set_timeout`, `webcam_get_stride`.
- `webcam_get_parameter_ex`, `webcam_get_parameter_range` y variantes normalizadas (0..1); balance de blancos.
- `WebcamInfo.path` ya existia en el layout original y ahora se rellena en ambas plataformas.
- Backend simulado + tests automaticos (`ctest`), sanitizers y CI en GitHub Actions
  (Linux x64/arm64, Windows x64/arm64), con release automatico al crear un tag `v*`.
- Install rules y pkg-config (`webcam.pc`).

### Lecciones (por que no hay "2.0.0")
Agregar un campo (`stride`) al final de `WebcamFrame` aumentaba el struct de 32 a 40 bytes. Un binding que
reserva 32 bytes (r3forth: `#camdata` con 4 celdas) sufria una escritura fuera de limites que pisaba la
variable siguiente. La estructura queda **congelada**; cualquier dato nuevo va por funciones aparte.

### Pendiente
- Timeout real en Windows (requiere `ReadSample` asincrono).
- Hot-plug por notificacion (hoy se detecta al capturar y se recupera con `webcam_reopen`).
- Firma de la DLL en los releases.
