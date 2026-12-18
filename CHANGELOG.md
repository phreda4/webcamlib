# Changelog

## 2.0.0

### Cambios que rompen compatibilidad (ABI/API)
- `WebcamFrame`: `timestamp_ms` pasa a `uint64_t` y se agrega `stride` (con signo) al final.
- `webcam_calc_frame_size` deja de ser parte de la API publica (ahora es interna).
- Nuevos valores en `WebcamPixelFormat` (`NV12`, `BGR24`, `BGR32`) y `WebcamParameter` (`WHITE_BALANCE`).
- Los codigos de error son ahora el enum `WebcamError` (`-1` y `-2` conservan su significado).
- **Orden de bytes definido y uniforme**: `RGB24` = R,G,B y `RGB32` = R,G,B,A en Linux y Windows
  (antes Windows entregaba B,G,R). Para el orden nativo de Windows usar `BGR24`/`BGR32`.
- SONAME `libwebcam.so.2`; solo se exportan los simbolos `webcam_*` documentados.

### Corregido
- Linux: el formato negociado por `S_FMT` ya no se ignora; se informa el real (`webcam_get_format`).
- Linux: `EINTR`/`EAGAIN` manejados; `poll` en vez de `select`; frames corruptos o truncados se descartan.
- Linux: `REQBUFS` podia devolver mas buffers que el arreglo interno (desbordamiento).
- Linux: el maximo de fps arrancaba en 30, por lo que camaras de 15 fps reportaban 30; redondeo de fps corregido (29.97 -> 30).
- Linux: exposicion automatica usaba `V4L2_EXPOSURE_AUTO`, rechazado por `uvcvideo`; ahora prueba `APERTURE_PRIORITY` primero.
- Linux: la enumeracion ya no tiene limite de 20 dispositivos y filtra nodos de metadata / sin formatos utilizables.
- Linux: los rangos de resolucion `STEPWISE`/`CONTINUOUS` se enumeran (minimo, maximo y resoluciones tipicas).
- Windows: se inicializa COM (`CoInitializeEx`) de forma balanceada en cada llamada.
- Windows: `ReadSample` ya trata samples vacios (`STREAMTICK`) y `ENDOFSTREAM`; el timestamp sale del sample.
- Windows: el stride real (con signo) se informa; se usa `Lock2D` y el frame se entrega siempre top-down logico.
- Windows: `webcam_set_auto(..., 0)` ya no fuerza el valor del control a 0.
- Windows: conversion UTF-8 de nombres sin riesgo de cadena sin terminador ni cortes en medio de un caracter.
- `webcam_find_best_format`: criterio lexicografico (formato > resolucion > fps >= 30) en lugar de un puntaje que mezclaba unidades.
- CMake: `BUILDING_DLL` solo se define para la DLL (antes tambien para el ejecutable de ejemplo).
- Ejemplo: usaba una funcion inexistente y hacia `free()` sobre un buffer del driver.

### Agregado
- Conversion por software (`webcam_convert_frame`): YUYV, I420, NV12, MJPEG, RGB/BGR -> RGB24/RGB32/BGR24/BGR32.
  Decodificador MJPEG con `stb_image` (incluye MJPEG sin tablas Huffman).
- Si la camara no entrega RGB/BGR nativo, la libreria negocia YUYV/MJPEG/NV12 y convierte sola.
- `webcam_reopen` y `WEBCAM_ERR_DISCONNECTED` para recuperar camaras desconectadas.
- `webcam_last_error`, `webcam_strerror`, `webcam_version_string`, `webcam_set_timeout`.
- `webcam_get_parameter_ex`, `webcam_get_parameter_range` y variantes normalizadas (0..1).
- Control de balance de blancos; control automatico de ganancia y balance de blancos.
- `WebcamInfo.path` (ruta de dispositivo / symbolic link).
- Backend simulado + tests automaticos (`ctest`), sanitizers y CI en GitHub Actions
  (Linux x64/arm64, Windows x64/arm64), con release automatico al crear un tag `v*`.
- Install rules, pkg-config (`webcam.pc`) y CRT estatico en MSVC.

### Pendiente
- Timeout real en Windows (requiere `ReadSample` asincrono).
- Hot-plug por notificacion (hoy se detecta al capturar y se recupera con `webcam_reopen`).
- Firma de la DLL en los releases.
