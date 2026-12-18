// ============================================================================
// webcam_linux.c - Backend Linux (V4L2, buffers mmap, zero-copy)
// ============================================================================
#ifdef __linux__

#define _POSIX_C_SOURCE 200809L
#include "webcam_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>

#define MAX_BUFFERS      4
#define MAX_VIDEO_NODES  64
#define MAX_BAD_FRAMES   8

struct Webcam {
    int fd;
    int device_index;
    int req_width, req_height;
    WebcamPixelFormat req_format;

    int actual_width, actual_height;
    WebcamPixelFormat format;        /* formato que ve el usuario */
    WebcamPixelFormat native_format; /* formato que entrega el driver */
    int native_stride;
    int last_stride;                 /* stride del ultimo frame entregado */
    int soft_convert;                /* 1 si hay conversion por software */

    struct { void *start; size_t length; } buffers[MAX_BUFFERS];
    int buffer_count;                /* buffers mapeados */
    int current_buffer_index;        /* -1 = ninguno retenido */
    int streaming;

    unsigned char *conv;             /* destino de la conversion por software */
    size_t conv_size;
    int timeout_ms;
};

/* ── Utilidades ────────────────────────────────────────────────────────── */

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do { r = ioctl(fd, req, arg); } while (r == -1 && errno == EINTR);
    return r;
}

static int errno_to_err(int e) {
    switch (e) {
        case ENODEV: case ENXIO: case EPIPE:    return WEBCAM_ERR_DISCONNECTED;
        case EBUSY:                             return WEBCAM_ERR_BUSY;
        case ENOENT: case EACCES: case EPERM:   return WEBCAM_ERR_NO_DEVICE;
        case EINVAL: case ENOTTY:               return WEBCAM_ERR_UNSUPPORTED;
        case ENOMEM:                            return WEBCAM_ERR_NOMEM;
        case ETIMEDOUT:                         return WEBCAM_ERR_TIMEOUT;
        default:                                return WEBCAM_ERR_IO;
    }
}

/* 0 = sin equivalente nativo en V4L2 (RGB32/BGR32 se obtienen por conversion) */
static uint32_t webcam_to_v4l2(WebcamPixelFormat f) {
    switch (f) {
        case WEBCAM_FMT_RGB24:  return V4L2_PIX_FMT_RGB24;
        case WEBCAM_FMT_BGR24:  return V4L2_PIX_FMT_BGR24;
        case WEBCAM_FMT_YUYV:   return V4L2_PIX_FMT_YUYV;
        case WEBCAM_FMT_YUV420: return V4L2_PIX_FMT_YUV420;
        case WEBCAM_FMT_NV12:   return V4L2_PIX_FMT_NV12;
        case WEBCAM_FMT_MJPEG:  return V4L2_PIX_FMT_MJPEG;
        default:                return 0;
    }
}

static int v4l2_to_webcam(uint32_t pf, WebcamPixelFormat *out) {
    switch (pf) {
        case V4L2_PIX_FMT_RGB24:  *out = WEBCAM_FMT_RGB24;  return 1;
        case V4L2_PIX_FMT_BGR24:  *out = WEBCAM_FMT_BGR24;  return 1;
        case V4L2_PIX_FMT_YUYV:   *out = WEBCAM_FMT_YUYV;   return 1;
        case V4L2_PIX_FMT_YUV420: *out = WEBCAM_FMT_YUV420; return 1;
        case V4L2_PIX_FMT_NV12:   *out = WEBCAM_FMT_NV12;   return 1;
        case V4L2_PIX_FMT_MJPEG:  *out = WEBCAM_FMT_MJPEG;  return 1;
        default:                  return 0;
    }
}

static uint64_t now_ms_monotonic(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void device_path(char *dst, size_t n, int index) {
    snprintf(dst, n, "/dev/video%d", index);
}

static uint32_t effective_caps(const struct v4l2_capability *cap) {
    return (cap->capabilities & V4L2_CAP_DEVICE_CAPS) ? cap->device_caps : cap->capabilities;
}

static int is_capture_device(const struct v4l2_capability *cap) {
    uint32_t c = effective_caps(cap);
#ifdef V4L2_CAP_META_CAPTURE
    if (c & V4L2_CAP_META_CAPTURE) return 0;
#endif
    return (c & V4L2_CAP_VIDEO_CAPTURE) && (c & V4L2_CAP_STREAMING);
}

static int device_has_supported_format(int fd) {
    struct v4l2_fmtdesc d;
    for (unsigned i = 0; ; i++) {
        memset(&d, 0, sizeof d);
        d.index = i;
        d.type  = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &d) < 0) return 0;
        WebcamPixelFormat f;
        if (v4l2_to_webcam(d.pixelformat, &f)) return 1;
    }
}

/* ── Enumeracion ───────────────────────────────────────────────────────── */

WEBCAM_API WebcamInfo* webcam_list_devices(int *count) {
    if (!count) { webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG); return NULL; }
    *count = 0;

    int cap_n = 8, found = 0;
    WebcamInfo *list = (WebcamInfo*)malloc((size_t)cap_n * sizeof(WebcamInfo));
    if (!list) { webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }

    for (int i = 0; i < MAX_VIDEO_NODES; i++) {
        char path[32];
        device_path(path, sizeof path, i);

        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        struct v4l2_capability cap;
        memset(&cap, 0, sizeof cap);
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && is_capture_device(&cap) &&
            device_has_supported_format(fd)) {

            if (found == cap_n) {
                WebcamInfo *n = (WebcamInfo*)realloc(list, (size_t)cap_n * 2 * sizeof(WebcamInfo));
                if (!n) { close(fd); break; }
                list = n; cap_n *= 2;
            }
            WebcamInfo *w = &list[found++];
            memset(w, 0, sizeof *w);
            w->index = i;
            snprintf(w->name, sizeof w->name, "%s", (const char*)cap.card);
            snprintf(w->path, sizeof w->path, "%s", path);
        }
        close(fd);
    }

    if (found == 0) { free(list); return NULL; }
    *count = found;
    return list;
}

/* ── Capacidades ───────────────────────────────────────────────────────── */

/* FPS maximo para formato/resolucion; 0 si el driver no informa intervalos */
static int query_max_fps(int fd, uint32_t pixfmt, uint32_t w, uint32_t h) {
    struct v4l2_frmivalenum fi;
    int best = 0;

    for (unsigned idx = 0; ; idx++) {
        memset(&fi, 0, sizeof fi);
        fi.index = idx; fi.pixel_format = pixfmt; fi.width = w; fi.height = h;
        if (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) < 0) break;

        struct v4l2_fract f = (fi.type == V4L2_FRMIVAL_TYPE_DISCRETE) ? fi.discrete : fi.stepwise.min;
        if (f.numerator > 0) {
            int fps = (int)((f.denominator + f.numerator / 2) / f.numerator);
            if (fps > best) best = fps;
        }
        if (fi.type != V4L2_FRMIVAL_TYPE_DISCRETE) break;
    }
    return best;
}

typedef struct { WebcamFormatInfo *v; int n, cap; } FmtList;

static int fmtlist_push(FmtList *l, WebcamCapabilities *caps, WebcamPixelFormat f,
                        uint32_t w, uint32_t h, int fps) {
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 32;
        WebcamFormatInfo *nv = (WebcamFormatInfo*)realloc(l->v, (size_t)nc * sizeof(WebcamFormatInfo));
        if (!nv) return 0;
        l->v = nv; l->cap = nc;
    }
    WebcamFormatInfo *e = &l->v[l->n++];
    e->format = f; e->width = (int)w; e->height = (int)h; e->fps = fps ? fps : 30;

    if ((int)w > caps->max_width)  caps->max_width  = (int)w;
    if ((int)h > caps->max_height) caps->max_height = (int)h;
    if ((int)w < caps->min_width)  caps->min_width  = (int)w;
    if ((int)h < caps->min_height) caps->min_height = (int)h;
    return 1;
}

static const struct { uint32_t w, h; } k_std_sizes[] = {
    {160,120},{320,240},{352,288},{640,360},{640,480},{800,600},{1024,768},
    {1280,720},{1280,960},{1600,1200},{1920,1080},{2560,1440},{3840,2160}
};

WebcamCapabilities* webcam_internal_query_capabilities(int device_index, int extended) {
    char path[32];
    device_path(path, sizeof path, device_index);

    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { webcam_internal_set_error(errno_to_err(errno)); return NULL; }

    WebcamCapabilities *caps = (WebcamCapabilities*)calloc(1, sizeof *caps);
    if (!caps) { close(fd); webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }
    caps->min_width = caps->min_height = 0x7FFFFFFF;

    FmtList list = {0};
    int oom = 0;

    for (unsigned fi = 0; !oom; fi++) {
        struct v4l2_fmtdesc fd_desc;
        memset(&fd_desc, 0, sizeof fd_desc);
        fd_desc.index = fi;
        fd_desc.type  = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &fd_desc) < 0) break;

        WebcamPixelFormat wf;
        if (!v4l2_to_webcam(fd_desc.pixelformat, &wf)) continue;
        if (!extended && wf > WEBCAM_FMT_MJPEG) continue;   /* API original: formatos 0..4 */

        for (unsigned si = 0; !oom; si++) {
            struct v4l2_frmsizeenum fs;
            memset(&fs, 0, sizeof fs);
            fs.index = si;
            fs.pixel_format = fd_desc.pixelformat;
            if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) < 0) break;

            if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                uint32_t w = fs.discrete.width, h = fs.discrete.height;
                oom = !fmtlist_push(&list, caps, wf, w, h,
                                    query_max_fps(fd, fd_desc.pixelformat, w, h));
            } else {
                /* STEPWISE / CONTINUOUS: minimo, maximo y resoluciones tipicas dentro del rango */
                uint32_t minw = fs.stepwise.min_width,  maxw = fs.stepwise.max_width;
                uint32_t minh = fs.stepwise.min_height, maxh = fs.stepwise.max_height;
                uint32_t sw = fs.stepwise.step_width ? fs.stepwise.step_width : 1;
                uint32_t sh = fs.stepwise.step_height ? fs.stepwise.step_height : 1;

                oom = !fmtlist_push(&list, caps, wf, minw, minh,
                                    query_max_fps(fd, fd_desc.pixelformat, minw, minh));
                for (size_t k = 0; extended && k < sizeof k_std_sizes / sizeof k_std_sizes[0] && !oom; k++) {
                    uint32_t w = k_std_sizes[k].w, h = k_std_sizes[k].h;
                    if (w <= minw || w >= maxw || h <= minh || h >= maxh) continue;
                    if ((w - minw) % sw || (h - minh) % sh) continue;
                    oom = !fmtlist_push(&list, caps, wf, w, h,
                                        query_max_fps(fd, fd_desc.pixelformat, w, h));
                }
                if (!oom && (maxw != minw || maxh != minh))
                    oom = !fmtlist_push(&list, caps, wf, maxw, maxh,
                                        query_max_fps(fd, fd_desc.pixelformat, maxw, maxh));
                break;   /* stepwise/continuous: una sola entrada de ENUM_FRAMESIZES */
            }
        }
    }
    close(fd);

    if (oom || list.n == 0) {
        free(list.v); free(caps);
        webcam_internal_set_error(oom ? WEBCAM_ERR_NOMEM : WEBCAM_ERR_FORMAT);
        return NULL;
    }
    caps->formats = list.v;
    caps->format_count = list.n;
    return caps;
}

/* ── Apertura / cierre ─────────────────────────────────────────────────── */

static void cam_stop(Webcam *cam) {
    if (cam->fd >= 0) {
        if (cam->streaming) {
            enum v4l2_buf_type t = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            xioctl(cam->fd, VIDIOC_STREAMOFF, &t);   /* devuelve todos los buffers a userspace */
        }
        for (int i = 0; i < cam->buffer_count; i++)
            if (cam->buffers[i].start && cam->buffers[i].start != MAP_FAILED)
                munmap(cam->buffers[i].start, cam->buffers[i].length);
        close(cam->fd);
    }
    cam->fd = -1;
    cam->streaming = 0;
    cam->buffer_count = 0;
    cam->current_buffer_index = -1;
    cam->last_stride = 0;
    memset(cam->buffers, 0, sizeof cam->buffers);
    free(cam->conv);
    cam->conv = NULL; cam->conv_size = 0;
}

/* Aplica S_FMT; devuelve 1 si el driver acepto exactamente `f`, 0 si cambio el formato,
 * -1 si fallo. `out` recibe lo que el driver dejo configurado. */
static int try_format(int fd, int w, int h, WebcamPixelFormat f, struct v4l2_format *out) {
    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.type                = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width       = (uint32_t)w;
    fmt.fmt.pix.height      = (uint32_t)h;
    fmt.fmt.pix.pixelformat = webcam_to_v4l2(f);
    fmt.fmt.pix.field       = V4L2_FIELD_NONE;
    if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) return -1;
    *out = fmt;
    return fmt.fmt.pix.pixelformat == webcam_to_v4l2(f);
}

static int negotiate_format(Webcam *cam) {
    WebcamPixelFormat cand[8];
    int n = 0;
    WebcamPixelFormat want = cam->req_format;
    int want_rgb = webcam_internal_is_rgb_family(want);

    if (webcam_to_v4l2(want)) cand[n++] = want;
    if (want_rgb) {
        /* La mayoria de webcams no entregan RGB: negociar un origen y convertir */
        static const WebcamPixelFormat fallback[] = {
            WEBCAM_FMT_YUYV, WEBCAM_FMT_MJPEG, WEBCAM_FMT_NV12, WEBCAM_FMT_YUV420,
            WEBCAM_FMT_RGB24, WEBCAM_FMT_BGR24 };
        for (size_t i = 0; i < sizeof fallback / sizeof fallback[0]; i++) {
            if (fallback[i] == want) continue;
            if (fallback[i] == WEBCAM_FMT_MJPEG && !webcam_internal_has_mjpeg()) continue;
            cand[n++] = fallback[i];
        }
    }
    if (n == 0) return WEBCAM_ERR_FORMAT;

    struct v4l2_format got;
    memset(&got, 0, sizeof got);
    int accepted = 0, any_ok = 0, last_errno = 0;
    WebcamPixelFormat native = want;

    for (int i = 0; i < n; i++) {
        int r = try_format(cam->fd, cam->req_width, cam->req_height, cand[i], &got);
        if (r < 0) { last_errno = errno; continue; }
        any_ok = 1;
        if (r == 1) { native = cand[i]; accepted = 1; break; }
    }
    if (!any_ok) return last_errno ? errno_to_err(last_errno) : WEBCAM_ERR_FORMAT;

    if (!accepted) {
        /* Solo valido para peticiones no-RGB: el driver impuso otro formato reconocible */
        if (want_rgb || !v4l2_to_webcam(got.fmt.pix.pixelformat, &native))
            return WEBCAM_ERR_FORMAT;
    }

    cam->actual_width   = (int)got.fmt.pix.width;
    cam->actual_height  = (int)got.fmt.pix.height;
    cam->native_format  = native;
    cam->native_stride  = got.fmt.pix.bytesperline ? (int)got.fmt.pix.bytesperline
                        : webcam_internal_min_stride(native, cam->actual_width);
    cam->soft_convert   = want_rgb && native != want;
    cam->format         = cam->soft_convert ? want : native;
    return WEBCAM_OK;
}

static int cam_start(Webcam *cam) {
    char path[32];
    device_path(path, sizeof path, cam->device_index);

    cam->fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (cam->fd < 0) return errno_to_err(errno);

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof cap);
    int rc;
    if (xioctl(cam->fd, VIDIOC_QUERYCAP, &cap) < 0) { rc = errno_to_err(errno); goto fail; }
    if (!is_capture_device(&cap))                   { rc = WEBCAM_ERR_NO_DEVICE; goto fail; }

    if ((rc = negotiate_format(cam)) != WEBCAM_OK) goto fail;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof req);
    req.count  = MAX_BUFFERS;
    req.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(cam->fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 1) {
        rc = errno ? errno_to_err(errno) : WEBCAM_ERR_IO; goto fail;
    }
    int nbuf = req.count > MAX_BUFFERS ? MAX_BUFFERS : (int)req.count;

    for (int i = 0; i < nbuf; i++) {
        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof buf);
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; buf.memory = V4L2_MEMORY_MMAP; buf.index = (uint32_t)i;
        if (xioctl(cam->fd, VIDIOC_QUERYBUF, &buf) < 0) { rc = errno_to_err(errno); goto fail; }

        void *p = mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, cam->fd, buf.m.offset);
        if (p == MAP_FAILED) { rc = WEBCAM_ERR_NOMEM; goto fail; }
        cam->buffers[i].start  = p;
        cam->buffers[i].length = buf.length;
        cam->buffer_count = i + 1;

        if (xioctl(cam->fd, VIDIOC_QBUF, &buf) < 0) { rc = errno_to_err(errno); goto fail; }
    }

    if (cam->soft_convert) {
        cam->conv_size = webcam_convert_size(cam->actual_width, cam->actual_height, cam->format);
        cam->conv = (unsigned char*)malloc(cam->conv_size);
        if (!cam->conv) { rc = WEBCAM_ERR_NOMEM; goto fail; }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(cam->fd, VIDIOC_STREAMON, &type) < 0) { rc = errno_to_err(errno); goto fail; }
    cam->streaming = 1;
    return WEBCAM_OK;

fail:
    cam_stop(cam);
    return rc;
}

WEBCAM_API Webcam* webcam_open(int width, int height, int device_index, WebcamPixelFormat format) {
    if (width <= 0 || height <= 0 || device_index < 0) {
        webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
        return NULL;
    }
    Webcam *cam = (Webcam*)calloc(1, sizeof *cam);
    if (!cam) { webcam_internal_set_error(WEBCAM_ERR_NOMEM); return NULL; }

    cam->fd = -1;
    cam->current_buffer_index = -1;
    cam->device_index = device_index;
    cam->req_width = width; cam->req_height = height; cam->req_format = format;
    cam->timeout_ms = WEBCAM_DEFAULT_TIMEOUT_MS;

    int rc = cam_start(cam);
    if (rc != WEBCAM_OK) { free(cam); webcam_internal_set_error(rc); return NULL; }
    webcam_internal_set_error(WEBCAM_OK);
    return cam;
}

WEBCAM_API int webcam_reopen(Webcam *cam) {
    if (!cam) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    cam_stop(cam);
    int rc = cam_start(cam);
    return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
}

WEBCAM_API void webcam_close(Webcam *cam) {
    if (!cam) return;
    cam_stop(cam);
    free(cam);
}

WEBCAM_API int webcam_set_timeout(Webcam *cam, int timeout_ms) {
    if (!cam || timeout_ms < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    cam->timeout_ms = timeout_ms;
    return WEBCAM_OK;
}

/* ── Captura ───────────────────────────────────────────────────────────── */

static void requeue(Webcam *cam, int index) {
    struct v4l2_buffer b;
    memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; b.memory = V4L2_MEMORY_MMAP; b.index = (uint32_t)index;
    xioctl(cam->fd, VIDIOC_QBUF, &b);
}

WEBCAM_API void webcam_release_frame(Webcam *cam) {
    if (!cam || cam->fd < 0 || cam->current_buffer_index < 0) return;
    requeue(cam, cam->current_buffer_index);
    cam->current_buffer_index = -1;
}

WEBCAM_API int webcam_capture(Webcam *cam, WebcamFrame *frame) {
    if (!cam || !frame) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (cam->fd < 0)    return webcam_internal_set_error(WEBCAM_ERR_DISCONNECTED);

    /* Auto-liberar el buffer anterior: evita el agotamiento del anillo de buffers */
    webcam_release_frame(cam);

    int bad = 0;
    for (;;) {
        struct pollfd pfd = { cam->fd, POLLIN, 0 };
        int r;
        do { r = poll(&pfd, 1, cam->timeout_ms); } while (r < 0 && errno == EINTR);
        if (r < 0)  return webcam_internal_set_error(errno_to_err(errno));
        if (r == 0) return webcam_internal_set_error(WEBCAM_ERR_TIMEOUT);
        if (!(pfd.revents & POLLIN))   /* POLLERR / POLLHUP / POLLNVAL: cable desconectado */
            return webcam_internal_set_error(WEBCAM_ERR_DISCONNECTED);

        struct v4l2_buffer buf;
        memset(&buf, 0, sizeof buf);
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; buf.memory = V4L2_MEMORY_MMAP;
        if (xioctl(cam->fd, VIDIOC_DQBUF, &buf) < 0) {
            if (errno == EAGAIN) continue;
            return webcam_internal_set_error(errno_to_err(errno));
        }
        if (buf.index >= (uint32_t)cam->buffer_count)
            return webcam_internal_set_error(WEBCAM_ERR_IO);

        /* Descartar frames corruptos o truncados */
        size_t expected = webcam_internal_frame_size(cam->native_format, cam->actual_width,
                                                      cam->actual_height, cam->native_stride);
        int corrupt = (buf.flags & V4L2_BUF_FLAG_ERROR) ||
                      (cam->native_format != WEBCAM_FMT_MJPEG && buf.bytesused &&
                       buf.bytesused < expected) ||
                      (cam->native_format == WEBCAM_FMT_MJPEG && buf.bytesused == 0);
        if (corrupt) {
            requeue(cam, (int)buf.index);
            if (++bad >= MAX_BAD_FRAMES) return webcam_internal_set_error(WEBCAM_ERR_IO);
            continue;
        }

        uint64_t ts;
        if ((buf.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC)
            ts = (uint64_t)buf.timestamp.tv_sec * 1000u + (uint64_t)buf.timestamp.tv_usec / 1000u;
        else
            ts = now_ms_monotonic();

        const unsigned char *src = (const unsigned char*)cam->buffers[buf.index].start;
        size_t used = buf.bytesused ? buf.bytesused : expected;

        if (cam->soft_convert) {
            WebcamSrc in = { src, cam->actual_width, cam->actual_height, (int)used,
                             cam->native_format, cam->native_stride };
            int rc = webcam_internal_convert(&in, cam->format, cam->conv, cam->conv_size);
            requeue(cam, (int)buf.index);   /* ya copiamos: devolver el buffer al driver */
            if (rc != WEBCAM_OK) {
                if (++bad >= MAX_BAD_FRAMES) return webcam_internal_set_error(rc);
                continue;   /* p. ej. JPEG truncado */
            }
            frame->data   = cam->conv;
            frame->size   = (int)cam->conv_size;
            cam->last_stride = cam->actual_width * webcam_internal_bpp(cam->format);
        } else {
            cam->current_buffer_index = (int)buf.index;
            frame->data   = src;                         /* ZERO-COPY */
            frame->size   = (int)used;
            cam->last_stride = cam->native_stride;
        }
        frame->width        = cam->actual_width;
        frame->height       = cam->actual_height;
        frame->format       = cam->format;
        frame->timestamp_ms = ts;
        return WEBCAM_OK;
    }
}

/* ── Informacion ───────────────────────────────────────────────────────── */

WEBCAM_API int webcam_get_stride(Webcam *cam) {
    return cam ? (cam->last_stride ? cam->last_stride : cam->native_stride) : 0;
}
WEBCAM_API int webcam_get_actual_width(Webcam *cam)  { return cam ? cam->actual_width  : 0; }
WEBCAM_API int webcam_get_actual_height(Webcam *cam) { return cam ? cam->actual_height : 0; }
WEBCAM_API WebcamPixelFormat webcam_get_format(Webcam *cam) {
    return cam ? cam->format : WEBCAM_FMT_YUYV;
}

/* ── Controles ─────────────────────────────────────────────────────────── */

typedef struct { uint32_t cid; uint32_t auto_cid; int exposure_menu; } CtrlMap;

static int ctrl_map(WebcamParameter p, CtrlMap *m) {
    memset(m, 0, sizeof *m);
    switch (p) {
        case WEBCAM_PARAM_BRIGHTNESS:    m->cid = V4L2_CID_BRIGHTNESS; return 1;
        case WEBCAM_PARAM_CONTRAST:      m->cid = V4L2_CID_CONTRAST;   return 1;
        case WEBCAM_PARAM_SATURATION:    m->cid = V4L2_CID_SATURATION; return 1;
        case WEBCAM_PARAM_SHARPNESS:     m->cid = V4L2_CID_SHARPNESS;  return 1;
        case WEBCAM_PARAM_ZOOM:          m->cid = V4L2_CID_ZOOM_ABSOLUTE; return 1;
        case WEBCAM_PARAM_EXPOSURE:      m->cid = V4L2_CID_EXPOSURE_ABSOLUTE;
                                         m->auto_cid = V4L2_CID_EXPOSURE_AUTO; m->exposure_menu = 1; return 1;
        case WEBCAM_PARAM_FOCUS:         m->cid = V4L2_CID_FOCUS_ABSOLUTE;
                                         m->auto_cid = V4L2_CID_FOCUS_AUTO; return 1;
        case WEBCAM_PARAM_GAIN:          m->cid = V4L2_CID_GAIN;
                                         m->auto_cid = V4L2_CID_AUTOGAIN; return 1;
        case WEBCAM_PARAM_WHITE_BALANCE: m->cid = V4L2_CID_WHITE_BALANCE_TEMPERATURE;
                                         m->auto_cid = V4L2_CID_AUTO_WHITE_BALANCE; return 1;
        default: return 0;
    }
}

static int ctrl_supported(int fd, uint32_t cid, struct v4l2_queryctrl *q) {
    memset(q, 0, sizeof *q);
    q->id = cid;
    return xioctl(fd, VIDIOC_QUERYCTRL, q) == 0 && !(q->flags & V4L2_CTRL_FLAG_DISABLED);
}

static int set_ctrl(int fd, uint32_t id, int32_t value) {
    struct v4l2_control c;
    c.id = id; c.value = value;
    return xioctl(fd, VIDIOC_S_CTRL, &c) == 0 ? 0 : errno_to_err(errno);
}

WEBCAM_API int webcam_get_parameter_range(Webcam *cam, WebcamParameter param, WebcamParamRange *range) {
    CtrlMap m; struct v4l2_queryctrl q;
    if (!cam || !range || cam->fd < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!ctrl_map(param, &m) || !ctrl_supported(cam->fd, m.cid, &q))
        return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);

    range->min = q.minimum; range->max = q.maximum;
    range->step = q.step > 0 ? q.step : 1; range->def = q.default_value;
    struct v4l2_queryctrl qa;
    range->has_auto = m.auto_cid && ctrl_supported(cam->fd, m.auto_cid, &qa);
    return WEBCAM_OK;
}

WEBCAM_API int webcam_get_parameter_ex(Webcam *cam, WebcamParameter param, long *value) {
    CtrlMap m;
    if (!cam || !value || cam->fd < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!ctrl_map(param, &m)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);
    struct v4l2_control c;
    c.id = m.cid; c.value = 0;
    if (xioctl(cam->fd, VIDIOC_G_CTRL, &c) < 0) return webcam_internal_set_error(errno_to_err(errno));
    *value = c.value;
    return WEBCAM_OK;
}

WEBCAM_API long webcam_get_parameter(Webcam *cam, WebcamParameter param) {
    long v = 0;
    return webcam_get_parameter_ex(cam, param, &v) == WEBCAM_OK ? v : -1;
}

WEBCAM_API int webcam_set_auto(Webcam *cam, WebcamParameter param, int is_auto) {
    CtrlMap m;
    if (!cam || cam->fd < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!ctrl_map(param, &m) || !m.auto_cid) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);

    int rc;
    if (m.exposure_menu) {
        if (!is_auto) rc = set_ctrl(cam->fd, m.auto_cid, V4L2_EXPOSURE_MANUAL);
        else {
            /* uvcvideo solo ofrece Manual y Aperture Priority; otros drivers, Auto */
            rc = set_ctrl(cam->fd, m.auto_cid, V4L2_EXPOSURE_APERTURE_PRIORITY);
            if (rc != WEBCAM_OK) rc = set_ctrl(cam->fd, m.auto_cid, V4L2_EXPOSURE_AUTO);
        }
    } else {
        rc = set_ctrl(cam->fd, m.auto_cid, is_auto ? 1 : 0);
    }
    return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
}

WEBCAM_API int webcam_set_parameter(Webcam *cam, WebcamParameter param, long value) {
    CtrlMap m;
    if (!cam || cam->fd < 0) return webcam_internal_set_error(WEBCAM_ERR_INVALID_ARG);
    if (!ctrl_map(param, &m)) return webcam_internal_set_error(WEBCAM_ERR_UNSUPPORTED);

    /* Escribir un valor manual exige salir del modo automatico (si existe) */
    if (m.auto_cid) webcam_set_auto(cam, param, 0);

    int rc = set_ctrl(cam->fd, m.cid, (int32_t)value);
    return rc == WEBCAM_OK ? WEBCAM_OK : webcam_internal_set_error(rc);
}

#endif /* __linux__ */
