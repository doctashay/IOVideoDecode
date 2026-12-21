#include "red_frame.h"
#include "packet64.h"
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif

int main(void)
{
    CGLPixelFormatAttribute attr[] = {kCGLPFAAccelerated, 0};
    CGLPixelFormatObj pf;
    CGLContextObj ctx;
    GLint count;
    if (CGLChoosePixelFormat(attr, &pf, &count) || !count || CGLCreateContext(pf, NULL, &ctx) ||
        CGLSetCurrentContext(ctx))
        return 1;
    printf("Renderer %s, GL bridge %d\n", glGetString(GL_RENDERER), iovd_gl_available());
    iovd_gl_pool *pool;
    int rc = iovd_gl_pool_create(2, &pool);
    if (rc) {
        printf("pool create %s\n", iovd_strerror(rc));
        return 2;
    }
    struct iovd_h264_config config = {0};
    struct iovd_h264_picture picture = {0};
    red_picture(&config, &picture);
    struct iovd_packet packet = {slice, sizeof(slice), 0, &picture, 0};
    iovd_async *q;
    struct iovd_sample sample = {config, packet, {0, 0, 0, 8, {IOVD_RANGE_LIMITED, IOVD_BT709}}};
    struct iovd_textures pairs[3] = {{0}};
    rc = iovd_async_create(IOVD_AUTO, 3, &q);
    if (rc)
        return 3;
    uint8_t avcc[sizeof(slice)];
    memcpy(avcc, slice, sizeof(slice));
    avcc[3] = sizeof(slice) - 4;
    for (int n = 0; !rc && n < 3; ++n) {
        sample.packet.pts = n;
        sample.packet.nal_length_size = n == 1 ? 4 : 0;
        sample.packet.data = n == 1 ? avcc : slice;
        if (n == 2)
            sample.config.level_idc = 31;
        rc = iovd_submit(q, &sample);
    }
    for (int n = 0; !rc && n < 3; ++n) {
        iovd_surface *f;
        rc = iovd_receive(q, 1, &f);
        if (rc)
            break;
        if (iovd_surface_info_get(f)->pts != n || iovd_async_close(q) != IOVD_IN_USE)
            return 6;
        if (n == 2 && (iovd_gl_pool_import(pool, f, 2000, &pairs[n]) != IOVD_AGAIN ||
                       iovd_gl_pool_release(pool, &pairs[0])))
            return 7;
        rc = iovd_gl_pool_import(pool, f, 2000, &pairs[n]);
        if (iovd_surface_release(f))
            return 8;
        if (rc)
            break;
        if (pairs[n].view.height != 88 || pairs[n].view.color.matrix != IOVD_BT709 ||
            iovd_gl_pool_close(pool) != IOVD_IN_USE)
            return 9;
        GLuint names[2] = {pairs[n].y, pairs[n].uv};
        for (int i = 0; !rc && i < 2; ++i) {
            uint8_t pixels[128 * 96] = {0};
            glBindTexture(GL_TEXTURE_2D, names[i]);
            glGetTexImage(GL_TEXTURE_2D, 0, i ? GL_RG : GL_RED, GL_UNSIGNED_BYTE, pixels);
            if (glGetError())
                return 4;
            for (unsigned j = 0; j < (sizeof(pixels) >> i); ++j)
                if (pixels[j] != (i ? (j & 1) ? 240 : 90 : 81)) {
                    fprintf(stderr, "plane %d byte %u got %u\n", i, j, pixels[j]);
                    return 5;
                }
        }
    }
    if (!rc && (pairs[2].y != pairs[0].y || pairs[2].uv != pairs[0].uv ||
                pairs[1].y == pairs[0].y || iovd_gl_pool_release(pool, &pairs[0]) != IOVD_INVALID ||
                iovd_gl_pool_release(pool, &pairs[1]) || iovd_gl_pool_release(pool, &pairs[2])))
        return 10;
    if (iovd_async_close(q))
        return 11;
    iovd_video *video;
    iovd_surface *f, *next;
    if (iovd_video_open(IOVD_CODEC_H264, avcc64, sizeof(avcc64), &video))
        return 12;
    for (int i = 0; i < 2; ++i) {
        struct iovd_textures textures;
        if (iovd_video_decode_gpu(video, slice64, sizeof(slice64), i, &f) ||
            iovd_video_decode_gpu(video, slice64, sizeof(slice64), i, &next) != IOVD_IN_USE ||
            iovd_gl_pool_import(pool, f, 2000, &textures) || iovd_surface_release(f) ||
            textures.width != 64 || textures.height != 64)
            return 13;
        uint8_t luma[64 * 64];
        glBindTexture(GL_TEXTURE_2D, textures.y);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_BYTE, luma);
        if (glGetError() || iovd_gl_pool_release(pool, &textures))
            return 14;
        for (unsigned j = 0; j < sizeof(luma); ++j)
            if (luma[j] != 81)
                return 15;
        iovd_video_flush(video);
    }
    iovd_video_close(video);
    if (iovd_gl_pool_close(pool))
        return 16;
    CGLSetCurrentContext(NULL);
    CGLDestroyContext(ctx);
    CGLDestroyPixelFormat(pf);
    printf("Async GPU reconfiguration, crop and pooled GL texture check %s\n", iovd_strerror(rc));
    return rc != 0;
}
