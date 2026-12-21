#ifndef IOVD_RED_FRAME_H
#define IOVD_RED_FRAME_H
#include <IOVideoDecode/IOVideoDecode.h>
#include <stdio.h>
#include <string.h>

/* One solid red Baseline IDR, encoded at QP 22. */
static const uint8_t slice[] = {
    0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0xf1, 0x18, 0xa0, 0x00, 0x21, 0x37, 0x1c, 0x00,
    0x04, 0x0f, 0x63, 0x80, 0x00, 0x87, 0x94, 0x9c, 0x9c, 0x9c, 0x9c, 0x9c, 0x9c, 0x9d, 0x75,
    0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75,
    0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5e,
};

static void red_picture(struct iovd_h264_config *config, struct iovd_h264_picture *picture)
{
    config->version = IOVD_VERSION;
    config->profile_idc = 66;
    config->level_idc = 30;
    config->coded_width = 128;
    config->coded_height = 96;
    config->max_num_ref_frames = 1;
    config->chroma_format_idc = 1;
    config->frame_mbs_only_flag = 1;

    picture->version = IOVD_VERSION;
    picture->sps_info_flags = IOVD_SPS_DIRECT_8X8 | IOVD_SPS_FRAME_ONLY;
    picture->pps_info_flags = IOVD_PPS_DEBLOCKING_CONTROL;
    picture->pic_order_cnt_type = 2;
    picture->pic_init_qp_minus26 = -4;
    picture->chroma_qp_index_offset = picture->second_chroma_qp_index_offset = -2;
    memset(picture->scaling_list_4x4, 16, sizeof(picture->scaling_list_4x4));
    memset(picture->scaling_list_8x8, 16, sizeof(picture->scaling_list_8x8));
}

static inline int check_red_frame(void)
{
    struct iovd_h264_config config = {0};
    struct iovd_h264_picture picture = {0};
    uint8_t frame[128 * 96 * 3 / 2];
    iovd_decoder *decoder;
    memset(frame, 0, sizeof(frame));

    red_picture(&config, &picture);
    int rc = iovd_open_h264(&config, &decoder);
    if (!rc) {
        const struct iovd_device *d = iovd_get_device(decoder);
        printf("Driver: %s (%s v%u)\n", d->name,
               d->client_type == IOVD_CLIENT_TYPE ? "iovd" : "rdnv", d->caps.version);
        rc = iovd_decode_h264(decoder, &picture, slice, sizeof(slice), frame, sizeof(frame));
        for (size_t i = 0; !rc && i < sizeof(frame); ++i) {
            int expected = i < 128 * 96 ? 81 : (i & 1) ? 240 : 90;
            if (frame[i] != expected)
                rc = IOVD_BAD_REPLY;
        }
        const uint32_t formats[] = {IOVD_PIX_NV12, IOVD_PIX_NV21, IOVD_PIX_I420, IOVD_PIX_YV12,
                                    IOVD_PIX_Y8};
        const char *names[] = {"NV12", "NV21", "I420", "YV12", "Y8"};
        for (unsigned f = 0; !rc && f < sizeof(formats) / sizeof(formats[0]); ++f) {
            struct iovd_frame out;
            memset(frame, 0, sizeof(frame));
            rc = iovd_frame_init(&out, formats[f], 128, 96, frame, sizeof(frame));
            if (!rc)
                rc = iovd_decode_h264_into(decoder, &picture, slice, sizeof(slice), &out);
            if (rc)
                break;
            for (size_t i = 0; i < sizeof(frame); ++i) {
                int expected = 81;
                if (i >= 128 * 96) {
                    switch (formats[f]) {
                    case IOVD_PIX_NV12: expected = (i & 1) ? 240 : 90; break;
                    case IOVD_PIX_NV21: expected = (i & 1) ? 90 : 240; break;
                    case IOVD_PIX_I420: expected = i < 128 * 120 ? 90 : 240; break;
                    case IOVD_PIX_YV12: expected = i < 128 * 120 ? 240 : 90; break;
                    case IOVD_PIX_Y8: expected = 0; break;
                    }
                }
                if (frame[i] != expected) {
                    fprintf(stderr, "%s mismatch at %lu (expected %d, got %u)\n",
                            names[f], (unsigned long)i, expected, frame[i]);
                    rc = IOVD_BAD_REPLY;
                    break;
                }
            }
            if (!rc)
                printf("Pixel verification: PASS (128x96 %s)\n", names[f]);
        }
        iovd_close(decoder);
    }
    if (rc) {
        fprintf(stderr, "Hardware decode: FAIL (%s)\n", iovd_strerror(rc));
        return 1;
    }
    puts("Hardware decode: PASS");
    return 0;
}
#endif
