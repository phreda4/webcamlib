// webcam_fake.h - Hooks de prueba del backend simulado (solo si WEBCAM_BACKEND_FAKE)
#ifndef WEBCAM_FAKE_H
#define WEBCAM_FAKE_H
#include "webcam.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Simula desconexion (1) / reconexion (0) de la camara */
WEBCAM_API void webcam_fake_set_disconnected(Webcam *cam, int disconnected);
#ifdef __cplusplus
}
#endif
#endif
