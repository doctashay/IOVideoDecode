#ifndef IOVD_STREAM_H
#define IOVD_STREAM_H
#include <IOVideoDecode/IOVideoDecode.h>
struct iovd_stream {
    iovd_decoder *decoder;
    struct iovd_h264_config config;
    uint32_t storage;
    int prefer_gpu;
};
int stream_held(const iovd_stream *s);
void surface_notify(iovd_surface *f, void (*released)(void *), void *context);
#ifdef IOVD_SOFTWARE
struct sw_decoder;
int sw_open(uint32_t codec, const void *extra, size_t bytes, struct sw_decoder **out);
int sw_send(struct sw_decoder *sw, const void *data, size_t bytes, int64_t pts);
int sw_receive(struct sw_decoder *sw, iovd_surface **out);
void sw_flush(struct sw_decoder *sw);
void sw_close(struct sw_decoder *sw);
int surface_create(uint32_t width, uint32_t height, int64_t pts, const struct iovd_metadata *metadata,
                   iovd_surface **out, uint8_t **pixels);
#endif
#endif
