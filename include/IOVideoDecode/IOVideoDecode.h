#ifndef IOVD_CLIENT_H
#define IOVD_CLIENT_H

#include <stddef.h>
#include "IOVideoDecodeABI.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IOVD_LIBRARY_VERSION "1.4.0"
#define IOVD_API_VERSION 1u

/* Compare the linked library with these headers before starting a session. */
const char *iovd_library_version(void);
uint32_t iovd_api_version(void);

typedef struct iovd_decoder iovd_decoder;

enum iovd_status {
    IOVD_OK = 0,
    IOVD_INVALID = -1,
    IOVD_UNSUPPORTED = -2,
    IOVD_IN_USE = -3,
    IOVD_IO_ERROR = -4,
    IOVD_BAD_REPLY = -5,
    IOVD_NO_MEMORY = -6,
    IOVD_GPU_PENDING = -7,
    IOVD_NEED_IDR = -8,
    IOVD_AGAIN = -9,
    IOVD_END = -10
};

struct iovd_device {
    char name[128];
    uint32_t client_type;
    struct iovd_caps caps;
};

/* The device pointer is valid for the callback only. */
typedef void (*iovd_device_callback)(const struct iovd_device *device, void *context);
int iovd_enumerate(iovd_device_callback callback, void *context);
int iovd_supports_h264(const struct iovd_caps *caps, const struct iovd_h264_config *config);

/* Start a new decoder for each configuration. Serialize calls per decoder. */
int iovd_open_h264(const struct iovd_h264_config *config, iovd_decoder **decoder);
const struct iovd_device *iovd_get_device(const iovd_decoder *decoder);

/* One access unit in decode order. Output is tightly packed NV12 at coded size. */
int iovd_decode_h264(iovd_decoder *decoder, const struct iovd_h264_picture *picture,
                     const void *annex_b, size_t bytes, void *nv12, size_t capacity);

/* Client-side layouts. The driver still returns NV12. */
enum iovd_pixel_format {
    IOVD_PIX_NV12 = 1, /* Y, UV */
    IOVD_PIX_NV21,     /* Y, VU */
    IOVD_PIX_I420,     /* Y, U, V */
    IOVD_PIX_YV12,     /* Y, V, U */
    IOVD_PIX_Y8        /* Luma only, original range */
};

struct iovd_plane {
    uint8_t *data;
    size_t stride, capacity;
};

struct iovd_frame {
    uint32_t format;
    struct iovd_plane planes[3];
};

/* Use separate, non-overlapping planes or initialize one contiguous buffer. */
int iovd_frame_init(struct iovd_frame *frame, uint32_t format, uint32_t width, uint32_t height,
                    void *buffer, size_t capacity);
int iovd_decode_h264_into(iovd_decoder *decoder, const struct iovd_h264_picture *picture,
                          const void *annex_b, size_t bytes, const struct iovd_frame *frame);

/* Additional output_mask bit synthesized for RadeonNI rdnv devices. */
#define IOVD_OUTPUT_RDN_GPU (1u << 31)

/* AUTO selects GPU only with a compatible current OpenGL context. */
enum iovd_storage { IOVD_AUTO = 0, IOVD_CPU = 1, IOVD_GPU = 2 };
typedef struct iovd_surface iovd_surface;

struct iovd_packet {
    const void *data;
    size_t bytes;
    int64_t pts;
    const struct iovd_h264_picture *picture;
    uint32_t nal_length_size; /* Annex B = 0, AVCC = 1, 2 or 4. */
};

struct iovd_surface_info {
    uint32_t storage, width, height;
    int64_t pts;
};

int iovd_open(const struct iovd_h264_config *config, uint32_t storage, iovd_decoder **decoder);
uint32_t iovd_storage_mode(const iovd_decoder *decoder);
/* Serialize decoder and surface calls. Release each returned reference once. */
int iovd_decode(iovd_decoder *decoder, const struct iovd_packet *packet, iovd_surface **surface);
/* CPU sessions can decode packets directly into caller-owned planes. */
int iovd_decode_into(iovd_decoder *decoder, const struct iovd_packet *packet,
                     const struct iovd_frame *frame);
const struct iovd_surface_info *iovd_surface_info_get(const iovd_surface *surface);
/* Borrowed packed NV12, valid until final release. GPU surfaces return NULL. */
const uint8_t *iovd_surface_nv12(const iovd_surface *surface);
iovd_surface *iovd_surface_retain(iovd_surface *surface);
int iovd_surface_release(iovd_surface *surface);

/* One import per GPU surface. Existing GL_TEXTURE_2D names, R8 and half-size RG8.
 * Timeout 1..2000 ms. On GPU_PENDING abandon both textures and the context. */
int iovd_gl_available(void);
int iovd_surface_to_gl(iovd_surface *surface, uint32_t y, uint32_t uv, uint32_t timeout_ms);

/* Crop in luma pixels. Color identifiers follow H.264 VUI. */
enum iovd_range { IOVD_RANGE_UNKNOWN, IOVD_RANGE_LIMITED, IOVD_RANGE_FULL };
enum iovd_matrix { IOVD_BT709 = 1, IOVD_BT470BG = 5, IOVD_SMPTE170M = 6, IOVD_BT2020_NCL = 9 };
struct iovd_color {
    uint32_t range, matrix, primaries, transfer, chroma_location;
};
struct iovd_metadata {
    uint32_t left, top, right, bottom;
    struct iovd_color color;
};
struct iovd_view {
    uint32_t width, height, stride;
    const uint8_t *y, *uv;
    float texcoords[4]; /* left, top, right, bottom in coded texture space */
    struct iovd_color color;
};

typedef struct iovd_stream iovd_stream;
typedef struct iovd_async iovd_async;
typedef struct iovd_gl_pool iovd_gl_pool;

struct iovd_sample {
    struct iovd_h264_config config;
    struct iovd_packet packet;
    struct iovd_metadata metadata;
};

int iovd_surface_view(const iovd_surface *surface, struct iovd_view *view);
int iovd_surface_copy(const iovd_surface *surface, const struct iovd_frame *destination);
/* Row-major transform from normalized (Y, U, V, 1) to nonlinear RGB. */
int iovd_color_transform(const struct iovd_color *color, float rows[3][4]);

int iovd_stream_create(uint32_t storage, iovd_stream **stream);
int iovd_stream_decode(iovd_stream *stream, const struct iovd_sample *sample, iovd_surface **surface);
/* Direct output preserves coded dimensions for callers managing crop and color. */
int iovd_stream_decode_into(iovd_stream *stream, const struct iovd_h264_config *config,
                            const struct iovd_packet *packet, const struct iovd_frame *frame);
const struct iovd_device *iovd_stream_device(const iovd_stream *stream);
void iovd_stream_close(iovd_stream *stream);

/* One consumer. A successful submit copies the packet and its picture. */
int iovd_async_create(uint32_t storage, unsigned depth, iovd_async **queue);
int iovd_submit(iovd_async *queue, const struct iovd_sample *sample);
int iovd_receive(iovd_async *queue, int wait, iovd_surface **surface);
int iovd_async_close(iovd_async *queue);

/* Current context only. Release after the last draw using this pair. */
struct iovd_textures {
    uint32_t y, uv, width, height;
    uint64_t serial;
    struct iovd_view view;
};
int iovd_gl_pool_create(unsigned capacity, iovd_gl_pool **pool);
int iovd_gl_pool_import(iovd_gl_pool *pool, iovd_surface *surface, uint32_t timeout_ms,
                        struct iovd_textures *textures);
int iovd_gl_pool_release(iovd_gl_pool *pool, const struct iovd_textures *textures);
int iovd_gl_pool_close(iovd_gl_pool *pool);

/* Packet decoders consume one complete demuxed access unit per send. */
#define IOVD_CODEC_MPEG2  (1u << 1)
#define IOVD_CODEC_MPEG4  (1u << 2)
#define IOVD_CODEC_VC1    (1u << 3)
#define IOVD_CODEC_HEVC   (1u << 4)
#define IOVD_CODEC_HEVC10 (1u << 5)
#define IOVD_CODEC_JPEG   (1u << 6)
typedef struct iovd_video iovd_video;

uint32_t iovd_software_codecs(void);
int iovd_video_open(uint32_t codec, const void *extra, size_t bytes, iovd_video **out);
int iovd_video_send(iovd_video *video, const void *data, size_t bytes, int64_t pts);
int iovd_video_receive(iovd_video *video, iovd_surface **out);
int iovd_video_drain(iovd_video *video);
void iovd_video_flush(iovd_video *video);
void iovd_video_close(iovd_video *video);

/* H.264 decode order, for clients doing their own display scheduling. */
int iovd_video_decode_gpu(iovd_video *video, const void *data, size_t bytes, int64_t pts,
                          iovd_surface **out);
int iovd_video_decode_into(iovd_video *video, const void *data, size_t bytes,
                           const struct iovd_frame *frame);

void iovd_close(iovd_decoder *decoder);
const char *iovd_strerror(int status);

#ifdef __cplusplus
}
#endif
#endif
