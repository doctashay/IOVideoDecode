/* Scan tables from RadeonNI rdnvd.c, MIT, copyright 2026 kouta-kun and Claude. */
#include "stream.h"
#include "rdnvd_h264.h"
#include <stdlib.h>
#include <string.h>

static const uint8_t zigzag4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
static const uint8_t zigzag8[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14,
	21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53,
	60, 61, 54, 47, 55, 62, 63
};

enum { ORDERED = 1, DIRECT = 2, GPU = 3, MAX_PACKET = 16 * 1024 * 1024 };
struct iovd_video {
    struct rdnvd_h264 *parser;
    iovd_stream *stream;
    struct iovd_packet packet;
    const struct iovd_frame *target;
    iovd_surface *queue[18], *gpu;
    unsigned count, pictures, mode;
    int draining, error;
#ifdef IOVD_SOFTWARE
    struct sw_decoder *sw;
#endif
};

static int decode(void *opaque, const struct rdnvd_h264_picture *pic, void **result)
{
    iovd_video *v = opaque;
    const struct rdnvd_h264_sps *s = pic->sps;
    const struct rdnvd_h264_pps *p = pic->pps;
    struct iovd_h264_picture q = {0};
    struct iovd_sample sample = {
        .config = {.version = IOVD_VERSION, .profile_idc = s->profile_idc, .level_idc = s->level_idc,
                   .coded_width = 16 * s->width_mbs, .coded_height = 16 * s->height_mbs,
                   .max_num_ref_frames = s->max_num_ref_frames, .chroma_format_idc = 1,
                   .frame_mbs_only_flag = 1},
        .packet = v->packet,
        .metadata = {s->crop_left, s->crop_top, s->crop_right, s->crop_bottom,
                     {s->range, s->matrix, s->primaries, s->transfer, s->location}}
    };
    if (++v->pictures != 1 || !v->packet.data)
        return v->error = IOVD_INVALID;
    if (!s->frame_mbs_only_flag || (s->level_idc == 11 && s->profile_idc != 100 &&
                                    (s->constraint_flags & 16)))
        return v->error = IOVD_UNSUPPORTED;
    sample.packet.picture = &q;
    q.version = IOVD_VERSION;
    q.sps_info_flags = IOVD_SPS_FRAME_ONLY | s->direct_8x8_inference_flag |
                       (s->delta_pic_order_always_zero_flag << 3);
    q.pps_info_flags = p->transform_8x8_mode_flag | (p->redundant_pic_cnt_present_flag << 1) |
                       (p->constrained_intra_pred_flag << 2) | (p->deblocking_filter_control_present_flag << 3) |
                       (p->weighted_bipred_idc << 4) | (p->weighted_pred_flag << 6) |
                       (p->bottom_field_pic_order_in_frame_present_flag << 7) | (p->entropy_coding_mode_flag << 8);
    q.log2_max_frame_num_minus4 = s->log2_max_frame_num_minus4;
    q.pic_order_cnt_type = s->pic_order_cnt_type;
    q.log2_max_pic_order_cnt_lsb_minus4 = s->log2_max_pic_order_cnt_lsb_minus4;
    q.pic_init_qp_minus26 = p->pic_init_qp_minus26;
    q.pic_init_qs_minus26 = p->pic_init_qs_minus26;
    q.chroma_qp_index_offset = p->chroma_qp_index_offset;
    q.second_chroma_qp_index_offset = p->second_chroma_qp_index_offset;
    if (pic->slice_type != 2)
        q.num_ref_idx_l0_active_minus1 = pic->num_ref_idx_active_minus1[0];
    if (pic->slice_type == 1)
        q.num_ref_idx_l1_active_minus1 = pic->num_ref_idx_active_minus1[1];
    q.frame_num = pic->frame_num;
    memcpy(q.field_order_cnt, pic->poc, sizeof(q.field_order_cnt));
    q.reference_count = pic->num_refs;
    for (unsigned i = 0; i < pic->num_refs; ++i) {
        if (pic->refs[i].is_long_term || pic->refs[i].is_non_existing)
            return v->error = IOVD_UNSUPPORTED;
        q.frame_num_list[i] = pic->refs[i].frame_num;
        memcpy(q.field_order_cnt_list[i], pic->refs[i].poc, sizeof(pic->refs[i].poc));
    }
    for (unsigned i = 0; i < 6; ++i)
        for (unsigned j = 0; j < 16; ++j)
            q.scaling_list_4x4[i][zigzag4[j]] = pic->scaling_list_4x4[i][j];
    for (unsigned i = 0; i < 2; ++i)
        for (unsigned j = 0; j < 64; ++j)
            q.scaling_list_8x8[i][zigzag8[j]] = pic->scaling_list_8x8[i][j];

    if (v->target) {
        v->error = iovd_stream_decode_into(v->stream, &sample.config, &sample.packet, v->target);
    } else {
        iovd_surface *f = NULL;
        v->error = iovd_stream_decode(v->stream, &sample, &f);
        if (v->mode == GPU)
            v->gpu = f;
        else
            *result = f;
    }
    return v->error;
}

static void output(void *opaque, void *surface, uint64_t pts, const struct rdnvd_h264_sps *s)
{
    iovd_video *v = opaque;
    (void)pts;
    (void)s;
    if (v->count >= sizeof(v->queue) / sizeof(v->queue[0]))
        v->error = IOVD_INVALID;
    else
        v->queue[v->count++] = iovd_surface_retain(surface);
}

static void release(void *opaque, void *surface)
{
    (void)opaque;
    iovd_surface_release(surface);
}

static int status(iovd_video *v, int code)
{
    if (v->error)
        return v->error;
    if (!code)
        return IOVD_OK;
    if (code == RDNVD_H264_UNSUPPORTED)
        return IOVD_UNSUPPORTED;
    return code == RDNVD_H264_NO_MEMORY ? IOVD_NO_MEMORY : IOVD_INVALID;
}

static int feed(iovd_video *v, const uint8_t *data, size_t bytes, int64_t pts)
{
    unsigned n = v->packet.nal_length_size;
    int rc;
    if (n)
        rc = rdnvd_h264_parser_feed_avcc(v->parser, data, bytes, n, pts);
    else {
        size_t i = 0;
        while (i < bytes && !data[i])
            ++i;
        if (i < 2 || i == bytes || data[i] != 1)
            return IOVD_INVALID;
        rc = rdnvd_h264_parser_feed_annexb(v->parser, data, bytes, pts);
    }
    return status(v, rc ? rc : rdnvd_h264_parser_end_au(v->parser));
}

#ifndef IOVD_SOFTWARE
uint32_t iovd_software_codecs(void) { return 0; }
#endif

int iovd_video_open(uint32_t codec, const void *extra, size_t bytes, iovd_video **out)
{
    static const struct rdnvd_h264_callbacks cb = {NULL, decode, output, release};
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if ((!extra && bytes) || bytes > MAX_PACKET)
        return IOVD_INVALID;
    iovd_video *v = calloc(1, sizeof(*v));
    if (!v)
        return IOVD_NO_MEMORY;
    int rc = IOVD_UNSUPPORTED;
    if (codec == IOVD_CODEC_H264) {
        v->parser = rdnvd_h264_parser_new(&cb, v);
        rc = v->parser ? iovd_stream_create(IOVD_CPU, &v->stream) : IOVD_NO_MEMORY;
        if (!rc && bytes) {
            if (*(const uint8_t *)extra == 1) {
                int n = rdnvd_h264_parser_avcc(v->parser, extra, bytes);
                if (n < 0)
                    rc = status(v, n);
                else if (n == 3)
                    rc = IOVD_UNSUPPORTED;
                else
                    v->packet.nal_length_size = n;
            } else {
                rc = feed(v, extra, bytes, 0);
            }
        }
    }
#ifdef IOVD_SOFTWARE
    else
        rc = sw_open(codec, extra, bytes, &v->sw);
#endif
    if (rc)
        iovd_video_close(v);
    else
        *out = v;
    return rc;
}

static int submit_au(iovd_video *v, const void *data, size_t bytes, int64_t pts,
                     const struct iovd_frame *target, unsigned mode)
{
    if (!v || v->draining || !data || !bytes || bytes > MAX_PACKET || (v->mode && v->mode != mode))
        return IOVD_INVALID;
#ifdef IOVD_SOFTWARE
    if (v->sw)
        return mode != ORDERED ? IOVD_UNSUPPORTED : sw_send(v->sw, data, bytes, pts);
#endif
    if (v->count)
        return IOVD_AGAIN;
    if (stream_held(v->stream))
        return IOVD_IN_USE;
    v->stream->storage = mode == GPU ? IOVD_GPU : IOVD_CPU;
    v->mode = mode;
    v->pictures = v->error = 0;
    v->packet.data = data;
    v->packet.bytes = bytes;
    v->packet.pts = pts;
    v->target = target;
    int rc = feed(v, data, bytes, pts);
    v->target = NULL;
    v->packet.data = NULL;
    if (!rc && !v->pictures && mode != ORDERED)
        rc = IOVD_NEED_IDR;
    if (rc)
        iovd_video_flush(v);
    return rc;
}

int iovd_video_send(iovd_video *v, const void *data, size_t bytes, int64_t pts)
{
    return submit_au(v, data, bytes, pts, NULL, ORDERED);
}

int iovd_video_decode_gpu(iovd_video *v, const void *data, size_t bytes, int64_t pts,
                          iovd_surface **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    int rc = submit_au(v, data, bytes, pts, NULL, GPU);
    if (!rc) {
        *out = v->gpu;
        v->gpu = NULL;
    }
    return rc;
}

int iovd_video_decode_into(iovd_video *v, const void *data, size_t bytes,
                           const struct iovd_frame *frame)
{
    return frame ? submit_au(v, data, bytes, 0, frame, DIRECT) : IOVD_INVALID;
}

int iovd_video_receive(iovd_video *v, iovd_surface **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!v || v->mode > ORDERED)
        return IOVD_INVALID;
#ifdef IOVD_SOFTWARE
    if (v->sw)
        return sw_receive(v->sw, out);
#endif
    if (!v->count)
        return v->draining ? IOVD_END : IOVD_AGAIN;
    *out = v->queue[0];
    memmove(v->queue, v->queue + 1, --v->count * sizeof(v->queue[0]));
    return IOVD_OK;
}

int iovd_video_drain(iovd_video *v)
{
    if (!v || v->mode > ORDERED)
        return IOVD_INVALID;
    if (v->draining)
        return IOVD_END;
    if (v->count)
        return IOVD_AGAIN;
    int rc;
#ifdef IOVD_SOFTWARE
    if (v->sw)
        rc = sw_send(v->sw, NULL, 0, 0);
    else
#endif
        rc = status(v, rdnvd_h264_parser_flush(v->parser, 0));
    if (!rc)
        v->draining = 1;
    return rc;
}

void iovd_video_flush(iovd_video *v)
{
    if (!v)
        return;
#ifdef IOVD_SOFTWARE
    if (v->sw) {
        sw_flush(v->sw);
        v->draining = 0;
        return;
    }
#endif
    iovd_surface_release(v->gpu);
    v->gpu = NULL;
    if (v->parser)
        rdnvd_h264_parser_flush(v->parser, 1);
    if (v->stream) {
        iovd_close(v->stream->decoder);
        v->stream->decoder = NULL;
    }
    while (v->count)
        iovd_surface_release(v->queue[--v->count]);
    v->draining = v->mode = v->error = 0;
}

void iovd_video_close(iovd_video *v)
{
    if (!v)
        return;
    iovd_video_flush(v);
#ifdef IOVD_SOFTWARE
    sw_close(v->sw);
#endif
    rdnvd_h264_parser_free(v->parser);
    iovd_stream_close(v->stream);
    free(v);
}
