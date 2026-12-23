/* libvideoaccel v1. Public, native-endian IOKit wire types for both word sizes. */
#ifndef IOVD_ABI_H
#define IOVD_ABI_H
#include <stdint.h>

#define IOVD_CLIENT_TYPE 0x696f7664u /* iovd */
#define IOVD_MAGIC 0x494f5644u       /* IOVD */
#define IOVD_VERSION 1u
enum {
    IOVD_QUERY = 0,
    IOVD_CREATE_H264 = 1,
    IOVD_DECODE_H264 = 2,
    IOVD_RELEASE = 3,
    IOVD_DESTROY = 4,
    IOVD_METHOD_COUNT = 5
};

#define IOVD_READY 1u
#define IOVD_BUSY 2u
#define IOVD_RETRY 4u
#define IOVD_CODEC_H264 1u
#define IOVD_OUTPUT_NV12 1u
#define IOVD_FORMAT_NV12 1u
#define IOVD_PROFILE_BASELINE 1u
#define IOVD_PROFILE_MAIN 2u
#define IOVD_PROFILE_HIGH 4u
#define IOVD_UPLOAD 0x100u
#define IOVD_OUTPUT0 0x101u
#define IOVD_OUTPUT1 0x102u
#define IOVD_OUTPUT_SLOTS 2u

/* QUERY has no input. READY means production decode; BUSY blocks new sessions.
 * RETRY alone indicates temporary query contention. All limits apply to H.264. */
struct iovd_caps {
    uint32_t version, bytes, magic, flags;
    uint32_t codec_mask, output_mask;
    uint32_t max_width, max_height, max_refs, profile_mask, level_mask;
    /* Level bits 0..14: 10,11,12,13,20,21,22,30,31,32,40,41,42,50,51. */
    uint32_t max_upload_bytes, max_sessions, max_inflight, output_slots;
    uint32_t reserved[17];
};
/* Validate a v1 reply before using flags, including a retry hint. */
static inline int iovd_valid_caps(const struct iovd_caps *c, uint64_t bytes)
{
    unsigned i;
    if (!c || bytes != sizeof(*c) || c->bytes != bytes || c->magic != IOVD_MAGIC ||
        c->version != IOVD_VERSION)
        return 0;
    for (i = 0; i < 17; ++i)
        if (c->reserved[i])
            return 0;
    if (!c->flags || c->flags == IOVD_RETRY)
        return !c->codec_mask && !c->output_mask;
    return (c->flags == IOVD_READY || c->flags == (IOVD_READY | IOVD_BUSY)) &&
           (c->codec_mask & IOVD_CODEC_H264) && (c->output_mask & IOVD_OUTPUT_NV12) &&
           c->max_width && c->max_height && c->max_refs && c->max_refs <= 16 &&
           (c->profile_mask & 7u) && (c->level_mask & 0x7fffu) && c->max_upload_bytes &&
           c->max_sessions && c->max_inflight == 1 && c->output_slots == IOVD_OUTPUT_SLOTS;
}

#define IOVD_SPS_DIRECT_8X8 (1u << 0)
#define IOVD_SPS_MBAFF (1u << 1)
#define IOVD_SPS_FRAME_ONLY (1u << 2)
#define IOVD_SPS_DELTA_POC_ZERO (1u << 3)

#define IOVD_PPS_TRANSFORM_8X8 (1u << 0)
#define IOVD_PPS_REDUNDANT_PIC_CNT (1u << 1)
#define IOVD_PPS_CONSTRAINED_INTRA (1u << 2)
#define IOVD_PPS_DEBLOCKING_CONTROL (1u << 3)
#define IOVD_PPS_WEIGHTED_BIPRED_SHIFT 4u /* two bits */
#define IOVD_PPS_WEIGHTED_PRED (1u << 6)
#define IOVD_PPS_PIC_ORDER_PRESENT (1u << 7)
#define IOVD_PPS_CABAC (1u << 8)

/* Zero unused fields, flags and reserved words. Set version on nested records.
 * H.264 v1 accepts progressive 8-bit 4:2:0, short-term references only. */
struct iovd_h264_config {
    uint32_t version;
    uint32_t profile_idc; /* 66, 77 or 100. */
    uint32_t level_idc;   /* Normalize SPS level 1b to 9; it is unsupported. */
    uint32_t coded_width;
    uint32_t coded_height;
    uint32_t max_num_ref_frames;
    uint32_t chroma_format_idc;
    uint32_t bit_depth_luma_minus8;
    uint32_t bit_depth_chroma_minus8;
    uint32_t frame_mbs_only_flag;
    uint32_t mb_adaptive_frame_field_flag;
    uint32_t reserved[3];
};

struct iovd_h264_picture {
    uint32_t version;
    uint32_t sps_info_flags; /* Bits 0..3: direct8x8, MBAFF, frame-only, delta-POC-zero. */
    uint32_t pps_info_flags; /* Bits 0..8, see IOVD_PPS_* above. */
    uint32_t log2_max_frame_num_minus4;
    uint32_t pic_order_cnt_type;
    uint32_t log2_max_pic_order_cnt_lsb_minus4;
    int32_t pic_init_qp_minus26;
    int32_t pic_init_qs_minus26;
    int32_t chroma_qp_index_offset;
    int32_t second_chroma_qp_index_offset;
    uint32_t num_slice_groups_minus1;
    uint32_t slice_group_map_type;
    uint32_t slice_group_change_rate_minus1;
    uint32_t num_ref_idx_l0_active_minus1;
    uint32_t num_ref_idx_l1_active_minus1;
    uint32_t field_pic_flag;
    uint32_t bottom_field_flag;
    uint32_t frame_num;
    uint32_t reference_count;
    uint32_t frame_num_list[16];
    int32_t field_order_cnt[2];
    int32_t field_order_cnt_list[16][2];
    /* Resolved, nonzero scaling weights in raster order, not H.264 scan order. */
    uint8_t scaling_list_4x4[6][16];
    uint8_t scaling_list_8x8[2][64];
    uint32_t reserved[4];
};

/* Tokens belong to one connection. bytes always includes the complete record.
 * CREATE returns one session, a writable upload and two read-only NV12 mappings.
 * DECODE consumes Annex B slices in decode order, one picture per synchronous call.
 * Start at an IDR with request_sequence 1. RELEASE each output by slot and sequence.
 * Unmap buffers before DESTROY. Closing the connection ends the session. */
struct iovd_token {
    uint32_t high, low;
};
struct iovd_create {
    uint32_t version, bytes;
    struct iovd_h264_config config;
    uint32_t flags, reserved[7];
};
struct iovd_session {
    uint32_t version, bytes;
    struct iovd_token session;
    uint32_t coded_width, coded_height, format, y_stride, uv_stride;
    uint32_t y_offset, uv_offset, output_bytes, upload_bytes;
    uint32_t output_slots, upload_memory_type, output0_memory_type;
    uint32_t output1_memory_type, reserved[15];
};
struct iovd_decode {
    uint32_t version, bytes;
    struct iovd_token session;
    uint32_t request_sequence, bitstream_bytes, reserved[2];
    struct iovd_h264_picture picture;
};
struct iovd_output {
    uint32_t version, bytes;
    struct iovd_token session;
    uint32_t request_sequence, output_sequence, slot, flags;
    uint32_t coded_width, coded_height, format, y_stride, uv_stride;
    uint32_t y_offset, uv_offset, output_bytes, reserved[16];
};
struct iovd_release {
    uint32_t version, bytes;
    struct iovd_token session;
    uint32_t output_sequence, slot, reserved[2];
};
struct iovd_destroy {
    uint32_t version, bytes;
    struct iovd_token session;
    uint32_t reserved[4];
};
#endif
