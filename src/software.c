#include "stream.h"
#include <libavcodec/avcodec.h>
#include <stdlib.h>
#include <string.h>

struct sw_decoder {
    AVCodecContext *ctx;
    AVFrame *frame;
};

static const struct {
    uint32_t codec;
    const char *decoder;
} codecs[] = {{IOVD_CODEC_MPEG2, "mpeg2video"}, {IOVD_CODEC_MPEG4, "mpeg4"}, {IOVD_CODEC_VC1, "vc1"}};

uint32_t iovd_software_codecs(void)
{
    uint32_t mask = 0;
    for (unsigned i = 0; i < sizeof(codecs) / sizeof(*codecs); ++i)
        if (avcodec_find_decoder_by_name(codecs[i].decoder))
            mask |= codecs[i].codec;
    return mask;
}

static int translate(int rc)
{
    if (!rc)
        return IOVD_OK;
    if (rc == AVERROR(EAGAIN))
        return IOVD_AGAIN;
    if (rc == AVERROR_EOF)
        return IOVD_END;
    if (rc == AVERROR(ENOMEM))
        return IOVD_NO_MEMORY;
    return IOVD_INVALID;
}

void sw_close(struct sw_decoder *s)
{
    if (s) {
        avcodec_free_context(&s->ctx);
        av_frame_free(&s->frame);
        free(s);
    }
}

int sw_open(uint32_t codec, const void *extra, size_t bytes, struct sw_decoder **out)
{
    const AVCodec *decoder = NULL;
    for (unsigned i = 0; i < sizeof(codecs) / sizeof(*codecs); ++i)
        if (codec == codecs[i].codec)
            decoder = avcodec_find_decoder_by_name(codecs[i].decoder);
    if (!decoder)
        return IOVD_UNSUPPORTED;
    struct sw_decoder *s = calloc(1, sizeof(*s));
    if (!s)
        return IOVD_NO_MEMORY;
    s->ctx = avcodec_alloc_context3(decoder);
    s->frame = av_frame_alloc();
    if (!s->ctx || !s->frame)
        goto oom;
    if (bytes) {
        s->ctx->extradata = av_mallocz(bytes + AV_INPUT_BUFFER_PADDING_SIZE);
        if (!s->ctx->extradata)
            goto oom;
        memcpy(s->ctx->extradata, extra, bytes);
        s->ctx->extradata_size = bytes;
    }
    s->ctx->max_pixels = 8192 * 8192;
    int rc = avcodec_open2(s->ctx, decoder, NULL);
    if (rc) {
        sw_close(s);
        return translate(rc);
    }
    *out = s;
    return IOVD_OK;
oom:
    sw_close(s);
    return IOVD_NO_MEMORY;
}

void sw_flush(struct sw_decoder *s) { avcodec_flush_buffers(s->ctx); }

int sw_send(struct sw_decoder *s, const void *data, size_t bytes, int64_t pts)
{
    if (!data)
        return translate(avcodec_send_packet(s->ctx, NULL));
    AVPacket *p = av_packet_alloc();
    if (!p)
        return IOVD_NO_MEMORY;
    int rc = av_new_packet(p, bytes);
    if (!rc) {
        p->pts = pts;
        memcpy(p->data, data, bytes);
        rc = avcodec_send_packet(s->ctx, p);
    }
    av_packet_free(&p);
    return translate(rc);
}

int sw_receive(struct sw_decoder *s, iovd_surface **out)
{
    AVFrame *f = s->frame;
    int rc = avcodec_receive_frame(s->ctx, f);
    if (rc)
        return translate(rc);
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) {
        av_frame_unref(f);
        return IOVD_UNSUPPORTED;
    }
    struct iovd_metadata m = {.color = {f->color_range, f->colorspace, f->color_primaries,
                                       f->color_trc, f->chroma_location}};
    int w = f->width, h = f->height;
    uint8_t *dst;
    rc = surface_create(w, h, f->pts, &m, out, &dst);
    if (!rc) {
        for (int y = 0; y < h; ++y)
            memcpy(dst + y * w, f->data[0] + (ptrdiff_t)y * f->linesize[0], w);
        dst += w * h;
        for (int y = 0; y < h / 2; ++y)
            for (int x = 0; x < w / 2; ++x) {
                *dst++ = f->data[1][(ptrdiff_t)y * f->linesize[1] + x];
                *dst++ = f->data[2][(ptrdiff_t)y * f->linesize[2] + x];
            }
    }
    av_frame_unref(f);
    return rc;
}
