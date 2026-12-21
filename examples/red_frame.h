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

static int check_red_frame(void)
{
    struct iovd_h264_config config = {0};
    struct iovd_h264_picture picture = {0};
    uint8_t frame[128 * 96 * 3 / 2];
    iovd_decoder *decoder;
    memset(frame, 0, sizeof(frame));

    config.version = IOVD_VERSION;
    config.profile_idc = 66;
    config.level_idc = 30;
    config.coded_width = 128;
    config.coded_height = 96;
    config.max_num_ref_frames = 1;
    config.chroma_format_idc = 1;
    config.frame_mbs_only_flag = 1;

    picture.version = IOVD_VERSION;
    picture.sps_info_flags = IOVD_SPS_DIRECT_8X8 | IOVD_SPS_FRAME_ONLY;
    picture.pps_info_flags = IOVD_PPS_DEBLOCKING_CONTROL;
    picture.pic_order_cnt_type = 2;
    picture.pic_init_qp_minus26 = -4;
    picture.chroma_qp_index_offset = picture.second_chroma_qp_index_offset = -2;
    memset(picture.scaling_list_4x4, 16, sizeof(picture.scaling_list_4x4));
    memset(picture.scaling_list_8x8, 16, sizeof(picture.scaling_list_8x8));

    int rc = iovd_open_h264(&config, &decoder);
    if (!rc) {
        const struct iovd_device *d = iovd_get_device(decoder);
        printf("Driver: %s (%s v%u)\n", d->name,
               d->client_type == IOVD_CLIENT_TYPE ? "iovd" : "rdnv", d->caps.version);
        rc = iovd_decode_h264(decoder, &picture, slice, sizeof(slice), frame, sizeof(frame));
        iovd_close(decoder);
    }
    if (rc) {
        fprintf(stderr, "Hardware decode: FAIL (%s)\n", iovd_strerror(rc));
        return 1;
    }
    puts("Hardware decode: PASS");
    for (size_t i = 0; i < sizeof(frame); ++i) {
        int expected = i < 128 * 96 ? 81 : (i & 1) ? 240 : 90;
        if (frame[i] != expected) {
            fprintf(stderr, "Pixel verification: FAIL at byte %lu (expected %d, got %u)\n",
                    (unsigned long)i, expected, frame[i]);
            return 1;
        }
    }
    puts("Pixel verification: PASS (128x96 NV12)");
    return 0;
}
#endif
