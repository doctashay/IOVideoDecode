#include <IOVideoDecode/IOVideoDecode.h>
#include <libavformat/avformat.h>
#include <stdio.h>
#include <stdlib.h>

static int emit(iovd_video *v)
{
    iovd_surface *f;
    int rc;
    while (!(rc = iovd_video_receive(v, &f))) {
        struct iovd_view view;
        if (iovd_surface_view(f, &view) || !view.y)
            exit(3);
        fprintf(stderr, "%lld %ux%u %u %u\n", (long long)iovd_surface_info_get(f)->pts,
                view.width, view.height, view.color.range, view.color.matrix);
        for (unsigned y = 0; y < view.height; ++y)
            if (fwrite(view.y + y * view.stride, 1, view.width, stdout) != view.width)
                exit(4);
        for (unsigned y = 0; y < view.height / 2; ++y)
            if (fwrite(view.uv + y * view.stride, 1, view.width, stdout) != view.width)
                exit(4);
        iovd_surface_release(f);
    }
    return rc;
}

int main(int argc, char **argv)
{
    AVFormatContext *fmt = NULL;
    if (argc != 2 || avformat_open_input(&fmt, argv[1], NULL, NULL) < 0 ||
        avformat_find_stream_info(fmt, NULL) < 0)
        return 1;
    int idx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (idx < 0)
        return 2;
    AVCodecParameters *par = fmt->streams[idx]->codecpar;
    uint32_t codec = par->codec_id == AV_CODEC_ID_H264 ? IOVD_CODEC_H264 :
                     par->codec_id == AV_CODEC_ID_MPEG2VIDEO ? IOVD_CODEC_MPEG2 :
                     par->codec_id == AV_CODEC_ID_MPEG4 ? IOVD_CODEC_MPEG4 :
                     par->codec_id == AV_CODEC_ID_VC1 ? IOVD_CODEC_VC1 : 0;
    iovd_video *v;
    int rc = iovd_video_open(codec, par->extradata, par->extradata_size, &v);
    AVPacket *p = av_packet_alloc();
    if (!p)
        return 5;
    while (!rc) {
        int r = av_read_frame(fmt, p);
        if (r == AVERROR_EOF)
            break;
        if (r < 0)
            return 6;
        if (p->stream_index == idx) {
            rc = iovd_video_send(v, p->data, p->size, p->pts);
            if (!rc) {
                rc = emit(v);
                if (rc == IOVD_AGAIN)
                    rc = 0;
            }
        }
        av_packet_unref(p);
    }
    if (!rc && !(rc = iovd_video_drain(v))) {
        rc = emit(v);
        if (rc == IOVD_END)
            rc = 0;
    }
    if (rc)
        fprintf(stderr, "iovd: %s\n", iovd_strerror(rc));
    iovd_video_close(v);
    av_packet_free(&p);
    avformat_close_input(&fmt);
    return rc != 0;
}
