#include "transport.h"
#include "gpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

enum scenario {
    NORMAL,
    LEGACY,
    NONE,
    BUSY,
    RETRY,
    STUCK,
    INVALID_MAGIC,
    INVALID_ABI,
    WRONG_CODEC,
    WRONG_FORMAT,
    BAD_RESERVED,
    BAD_FLAGS,
    INVALID_LENGTH,
    UNSUPPORTED_PROFILE,
    CREATE_FAILED,
    OVERLAP,
    BAD_TOKEN,
    BAD_STRIDE,
    SHORT_MAP,
    MAP_FAILED,
    BAD_SEQUENCE,
    BAD_SLOT,
    BAD_OUTPUT,
    RELEASE_FAILED,
    DECODE_BUSY,
    SECOND_DEVICE,
    MIXED,
    PACKET,
    ACCESS_FAILED
};
static enum scenario mode;
static unsigned legacy_opens, connections, mappings, creates, destroys;
static unsigned outputs, releases, queries, waits, visits;
static uint8_t upload[4096], frames[2][80 * 96];
static const uint8_t idr[] = {0, 0, 0, 1, 0x65, 1};
#include "packet64.h"
static struct iovd_h264_config cfg;
static struct iovd_h264_picture picture;
static struct iovd_caps caps;

static int pack_result = PACK_UNSUPPORTED, gpu, pending, bad_gpu, retire_error;

int gpu_pack_current(const struct gpu_pack *r)
{
    if (!r)
        return pack_result == PACK_UNSUPPORTED ? PACK_UNSUPPORTED : PACK_OK;
    CHECK(sizeof(*r) == 96 && r->version == 1 && r->bytes == 96 && !r->flags);
    CHECK(r->connection == 1 && r->token[7] == outputs && r->width == 64 && r->height == 64);
    CHECK(r->y == 10 && r->uv == 11 && r->timeout == 100);
    return pack_result;
}

static void reset(enum scenario test)
{
    CHECK(connections == 0 && mappings == 0);
    mode = test;
    pack_result = PACK_UNSUPPORTED;
    gpu = pending = bad_gpu = retire_error = 0;
    legacy_opens = creates = destroys = outputs = releases = queries = waits = visits = 0;
}

int transport_list(iovd_visit visit, void *ctx)
{
    if (!visit(1, "First", ctx) && (mode == SECOND_DEVICE || mode == MIXED))
        visit(2, "Second", ctx);
    return IOVD_OK;
}

int transport_open(iovd_handle service, uint32_t type, iovd_handle *port)
{
    if (type == IOVD_LEGACY_TYPE) {
        ++legacy_opens;
        CHECK(mode == LEGACY || mode == NONE);
    } else {
        CHECK(type == IOVD_CLIENT_TYPE);
        if (mode == LEGACY || (mode == MIXED && service == 1))
            return IOVD_UNSUPPORTED;
        if (mode == ACCESS_FAILED)
            return IOVD_IO_ERROR;
    }
    if (mode == NONE)
        return IOVD_UNSUPPORTED;
    ++connections;
    *port = service;
    return IOVD_OK;
}

void transport_close(iovd_handle port)
{
    CHECK(port && connections == 1 && !mappings);
    --connections;
}

void transport_wait(void) { ++waits; }

int transport_map(iovd_handle port, uint32_t type, int readonly, void **address, size_t *bytes)
{
    CHECK(port && type == IOVD_UPLOAD + mappings);
    CHECK(readonly == (type != IOVD_UPLOAD));
    if (type == IOVD_OUTPUT1 && mode == MAP_FAILED)
        return IOVD_IO_ERROR;
    *address = readonly ? frames[type - IOVD_OUTPUT0] : upload;
    *bytes = readonly ? sizeof(frames[0]) : sizeof(upload);
    if (mode == SHORT_MAP && type == IOVD_OUTPUT1)
        --*bytes;
    ++mappings;
    return IOVD_OK;
}

void transport_unmap(iovd_handle port, uint32_t type, void *address)
{
    CHECK(port && address && mappings && type == IOVD_UPLOAD + mappings - 1);
    --mappings;
}

static int reply(iovd_handle port, void *out)
{
    ++queries;
    if (mode == LEGACY) {
        uint32_t old[32] = {1, 128, 19, 0, 1920, 1088, 16, 7, 0x7fff, 4096, 1, 1, 2};
        memcpy(out, old, sizeof(old));
        return IOVD_OK;
    }
    struct iovd_caps *c = out;
    *c = caps;
    switch (mode) {
    case BUSY:
        c->flags |= IOVD_BUSY;
        break;
    case INVALID_ABI:
        ++c->version;
        break;
    case INVALID_MAGIC:
        c->magic = 0;
        break;
    case BAD_RESERVED:
        c->reserved[16] = 1;
        break;
    case BAD_FLAGS:
        c->flags |= IOVD_RETRY;
        break;
    case WRONG_CODEC:
        c->codec_mask = 2;
        break;
    case WRONG_FORMAT:
        c->output_mask = 2;
        break;
    case INVALID_LENGTH:
        --c->bytes;
        break;
    case UNSUPPORTED_PROFILE:
        c->profile_mask = IOVD_PROFILE_HIGH;
        break;
    case SECOND_DEVICE:
        if (port == 1)
            c->flags |= IOVD_BUSY;
        break;
    case STUCK:
    case RETRY:
        if (mode == STUCK || queries < 3) {
            c->flags = IOVD_RETRY;
            c->codec_mask = c->output_mask = 0;
        }
        break;
    default:
        break;
    }
    return IOVD_OK;
}

int transport_call(iovd_handle port, uint32_t op, const void *in, size_t n, void *out, size_t m)
{
    CHECK(port && connections == 1);
    switch (op) {
    case IOVD_QUERY:
        CHECK(!in && !n && m == 128);
        return reply(port, out);
    case IOVD_CREATE_H264: {
        const struct iovd_create *req = in;
        struct iovd_session *s = out;
        CHECK(n == 96 && m == 128 && req->bytes == n && req->flags == (gpu ? 2u : 0u));
        if (mode == MIXED) {
            CHECK(req->config.level_idc == 30 + creates);
            outputs = releases = 0;
        } else {
            CHECK(req->version == 1 && !memcmp(&req->config, &cfg, sizeof(cfg)));
        }
        if (mode == CREATE_FAILED)
            return IOVD_IN_USE;
        ++creates;
        s->version = 1;
        s->bytes = m;
        s->session.low = mode == BAD_TOKEN ? 0 : 42;
        s->coded_width = s->coded_height = 64;
        s->format = IOVD_FORMAT_NV12;
        s->y_stride = mode == BAD_STRIDE ? UINT32_MAX : 80;
        s->uv_stride = 80;
        s->uv_offset = mode == OVERLAP ? 48 : 80 * 64;
        s->output_bytes = sizeof(frames[0]);
        s->upload_bytes = sizeof(upload);
        s->upload_memory_type = IOVD_UPLOAD;
        if (gpu)
            return IOVD_OK;
        s->output_slots = 2;
        s->output0_memory_type = IOVD_OUTPUT0;
        s->output1_memory_type = IOVD_OUTPUT1;
        return IOVD_OK;
    }
    case RDN_GPU_DECODE: {
        const struct iovd_decode *req = in;
        struct gpu_output *o = out;
        CHECK(gpu && mappings == 1 && n == 548 && m == 64 && req->session.low == 42);
        CHECK(!memcmp(upload, idr, sizeof(idr)) && req->request_sequence == outputs + 1);
        o->version = 1;
        o->bytes = m;
        o->width = o->height = 64;
        o->sequence = ++outputs;
        o->layout = bad_gpu ? 2 : 1;
        o->token[7] = outputs;
        return IOVD_OK;
    }
    case RDN_GPU_RETIRE: {
        const struct gpu_retire *r = in;
        CHECK(gpu && n == 64 && !m && !out && r->version == 1 && r->bytes == 64);
        CHECK(r->role == 1 && r->token[7] == outputs && r->pending == (unsigned)pending);
        ++releases;
        return retire_error ? IOVD_IO_ERROR : IOVD_OK;
    }
    case IOVD_DECODE_H264: {
        const struct iovd_decode *req = in;
        struct iovd_output *o = out;
        CHECK(n == 548 && m == 128 && req->bytes == n && req->version == 1);
        CHECK(req->session.low == 42 && req->request_sequence == outputs + 1);
        CHECK(mappings == 3);
        if (mode == PACKET) {
            CHECK(req->bitstream_bytes == sizeof(slice64) && upload[3] == 1);
            CHECK(!memcmp(upload + 4, slice64 + 4, sizeof(slice64) - 4));
            CHECK(req->picture.pic_order_cnt_type == 2 && !req->picture.reference_count);
            CHECK(req->picture.scaling_list_4x4[0][0] == 16);
        } else {
            CHECK(req->bitstream_bytes == sizeof(idr));
            CHECK(!memcmp(upload, idr, sizeof(idr)));
        }
        if (mode == DECODE_BUSY)
            return IOVD_IN_USE;
        o->version = 1;
        o->bytes = m;
        o->session.low = 42;
        o->slot = outputs % 2;
        for (unsigned i = 0; i < 96; ++i)
            for (unsigned x = 0; x < 64; ++x)
                frames[o->slot][80 * i + x] = i + outputs + (i < 64 ? 0 : x);
        o->request_sequence = o->output_sequence = ++outputs;
        o->coded_width = o->coded_height = 64;
        o->format = IOVD_FORMAT_NV12;
        o->y_stride = o->uv_stride = 80;
        o->uv_offset = 80 * 64;
        o->output_bytes = sizeof(frames[0]);
        if (mode == BAD_SEQUENCE)
            ++o->output_sequence;
        if (mode == BAD_SLOT)
            o->slot = 2;
        if (mode == BAD_OUTPUT)
            ++o->uv_offset;
        return IOVD_OK;
    }
    case IOVD_RELEASE: {
        const struct iovd_release *r = in;
        CHECK(n == 32 && !out && !m && r->session.low == 42 && r->bytes == n);
        CHECK(r->slot == releases % 2 && r->output_sequence == releases + 1);
        ++releases;
        return mode == RELEASE_FAILED ? IOVD_IO_ERROR : IOVD_OK;
    }
    case IOVD_DESTROY:
        CHECK(n == 32 && !out && !m && mappings == 0);
        CHECK(((const struct iovd_destroy *)in)->session.low == 42);
        ++destroys;
        return IOVD_OK;
    default:
        CHECK(0);
        return IOVD_UNSUPPORTED;
    }
}

static void expect_open(enum scenario scenario, int result)
{
    reset(scenario);
    iovd_decoder *d = NULL;
    CHECK(iovd_open_h264(&cfg, &d) == result);
    CHECK((d != NULL) == (result == IOVD_OK));
    if (d && mode == SECOND_DEVICE)
        CHECK(!strcmp(iovd_get_device(d)->name, "Second"));
    iovd_close(d);
    CHECK(legacy_opens == (mode == LEGACY || mode == NONE));
    if (mode == SHORT_MAP || mode == MAP_FAILED)
        CHECK(destroys == 1);
}

static void decode(enum scenario scenario)
{
    reset(scenario);
    iovd_decoder *d;
    uint8_t nv12[64 * 96];
    CHECK(!iovd_open_h264(&cfg, &d));
    CHECK(iovd_decode_h264(d, &picture, idr, sizeof(idr), nv12, sizeof(nv12) - 1) == IOVD_INVALID);
    CHECK(iovd_decode_h264(d, &picture, idr, sizeof(upload) + 1, nv12, sizeof(nv12)) ==
          IOVD_INVALID);
    if (mode == DECODE_BUSY) {
        CHECK(iovd_decode_h264(d, &picture, idr, sizeof(idr), nv12, sizeof(nv12)) == IOVD_IN_USE);
        mode = NORMAL;
    }
    for (unsigned i = 0; i < 3; ++i) {
        int rc = iovd_decode_h264(d, &picture, idr, sizeof(idr), nv12, sizeof(nv12));
        if (mode == NORMAL || mode == LEGACY) {
            CHECK(!rc && releases == i + 1);
            for (unsigned j = 0; j < sizeof(nv12); ++j)
                CHECK(nv12[j] == j / 64 + i + (j < 4096 ? 0 : j % 64));
        } else {
            CHECK(rc == (mode == RELEASE_FAILED ? IOVD_IO_ERROR : IOVD_BAD_REPLY));
            CHECK(!connections && !mappings);
            break;
        }
    }
    iovd_close(d);
    CHECK(destroys == 1 && !connections && !mappings);
}

static void layouts(void)
{
    reset(NORMAL);
    iovd_decoder *d;
    uint8_t buf[64 * 96], chroma[2][32 * 39];
    struct iovd_frame f;
    CHECK(!iovd_open_h264(&cfg, &d));
    CHECK(iovd_frame_init(&f, 0, 64, 64, buf, sizeof(buf)) == IOVD_INVALID);
    CHECK(iovd_frame_init(&f, IOVD_PIX_I420, 64, 63, buf, sizeof(buf)) == IOVD_INVALID);
    CHECK(iovd_frame_init(&f, IOVD_PIX_NV12, 64, 64, buf, sizeof(buf) - 1) == IOVD_INVALID);
    CHECK(iovd_frame_init(&f, IOVD_PIX_Y8, 64, 64, buf, 4096) == IOVD_OK);
    CHECK(!iovd_frame_init(&f, IOVD_PIX_I420, 64, 64, buf, sizeof(buf)));
    CHECK(f.planes[1].data == buf + 4096 && f.planes[2].data == buf + 5120);
    f.planes[2] = f.planes[1];
    CHECK(iovd_decode_h264_into(d, &picture, idr, sizeof(idr), &f) == IOVD_INVALID);
    f.planes[2] = (struct iovd_plane){chroma[1], SIZE_MAX, sizeof(chroma[1])};
    CHECK(iovd_decode_h264_into(d, &picture, idr, sizeof(idr), &f) == IOVD_INVALID);
    f.planes[2].stride = 31;
    CHECK(iovd_decode_h264_into(d, &picture, idr, sizeof(idr), &f) == IOVD_INVALID);
    f.planes[2].stride = 39;
    f.planes[2].capacity = 39 * 31 + 31;
    CHECK(iovd_decode_h264_into(d, &picture, idr, sizeof(idr), &f) == IOVD_INVALID);
    CHECK(!outputs && !releases);
    for (unsigned i = 0; i < 2; ++i)
        f.planes[i + 1] = (struct iovd_plane){chroma[i], 39, 39 * 31 + 32};
    for (unsigned pass = 0; pass < 2; ++pass) {
        f.format = pass ? IOVD_PIX_YV12 : IOVD_PIX_I420;
        memset(chroma, 0xff, sizeof(chroma));
        CHECK(!iovd_decode_h264_into(d, &picture, idr, sizeof(idr), &f));
        for (unsigned i = 0; i < 2; ++i)
            for (unsigned y = 0; y < 32; ++y)
                for (unsigned x = 0; x < 39; ++x)
                    CHECK(chroma[i][39 * y + x] ==
                          (x < 32 ? 64 + y + pass + 2 * x + (i ^ pass) : 255));
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        memset(buf, 0xff, sizeof(buf));
        CHECK(!iovd_frame_init(&f, pass ? IOVD_PIX_Y8 : IOVD_PIX_NV21, 64, 64, buf, sizeof(buf)));
        CHECK(!iovd_decode_h264_into(d, &picture, idr, sizeof(idr), &f));
        for (unsigned i = 0; i < sizeof(buf); ++i) {
            unsigned value = i / 64 + pass + 2;
            if (i >= 4096)
                value = pass ? 255 : value + ((i % 64) ^ 1);
            CHECK(buf[i] == value);
        }
    }
    CHECK(outputs == 4 && releases == 4);
    iovd_close(d);
}

static void count(const struct iovd_device *d, void *unused)
{
    (void)unused;
    CHECK(d->client_type == IOVD_CLIENT_TYPE && d->caps.flags & IOVD_READY);
    ++visits;
}

static void surfaces(void)
{
    iovd_decoder *d;
    iovd_surface *f, *other;
    const uint8_t avcc[] = {0, 2, 0x67, 2, 0, 2, 0x65, 1};
    const uint8_t annex[] = {0, 0, 1, 9, 0x10, 0, 0, 1, 0x65, 1};
    struct iovd_packet p = {avcc, sizeof(avcc), -47, &picture, 2};
    reset(NORMAL);
    CHECK(iovd_open(&cfg, IOVD_GPU, &d) == IOVD_UNSUPPORTED && !d && !creates);
    pack_result = PACK_OK;
    CHECK(!iovd_open(&cfg, IOVD_AUTO, &d) && iovd_storage_mode(d) == IOVD_CPU);
    --p.bytes;
    CHECK(iovd_decode(d, &p, &f) == IOVD_INVALID && !f && !outputs);
    ++p.bytes;
    CHECK(!iovd_decode(d, &p, &f) && outputs == releases);
    CHECK(iovd_surface_info_get(f)->pts == -47 && iovd_surface_info_get(f)->width == 64);
    CHECK(iovd_surface_to_gl(f, 10, 11, 100) == IOVD_UNSUPPORTED);
    uint8_t nv12[64 * 96];
    struct iovd_frame target;
    CHECK(!iovd_frame_init(&target, IOVD_PIX_NV12, 64, 64, nv12, sizeof(nv12)));
    CHECK(!iovd_decode_into(d, &p, &target) && nv12[64] == 2 && releases == 2);
    target.planes[1].capacity--;
    CHECK(iovd_decode_into(d, &p, &target) == IOVD_INVALID && outputs == 2);
    iovd_close(d);
    CHECK(!connections && iovd_surface_nv12(f)[64] == 1);
    CHECK(!iovd_surface_release(f));

    p = (struct iovd_packet){annex, sizeof(annex), 77, &picture, 0};
    reset(LEGACY);
    CHECK(!iovd_open(&cfg, IOVD_AUTO, &d) && iovd_storage_mode(d) == IOVD_CPU);
    iovd_close(d);
    for (int test = 0; test < 5; ++test) {
        reset(LEGACY);
        gpu = 1;
        pack_result = PACK_OK;
        CHECK(!iovd_open(&cfg, IOVD_AUTO, &d) && iovd_storage_mode(d) == IOVD_GPU);
        if (test == 4) {
            bad_gpu = 1;
            CHECK(iovd_decode(d, &p, &f) == IOVD_BAD_REPLY && !f && !connections);
            iovd_close(d);
            continue;
        }
        CHECK(!iovd_decode(d, &p, &f) && !iovd_surface_nv12(f));
        CHECK(iovd_surface_retain(f) == f && !iovd_surface_release(f) && !releases);
        CHECK(iovd_decode(d, &p, &other) == IOVD_IN_USE && !other && outputs == 1);
        CHECK(iovd_surface_to_gl(f, 10, 10, 100) == IOVD_INVALID);
        if (test == 0) {
            iovd_close(d);
            CHECK(connections && !destroys);
            CHECK(!iovd_surface_to_gl(f, 10, 11, 100));
            CHECK(iovd_surface_to_gl(f, 10, 11, 100) == IOVD_IN_USE);
            CHECK(!iovd_surface_release(f));
        } else {
            pending = test == 1;
            retire_error = test == 2;
            pack_result = pending ? PACK_PENDING : PACK_FAILED;
            CHECK(iovd_surface_to_gl(f, 10, 11, 100) ==
                  (pending ? IOVD_GPU_PENDING : IOVD_IO_ERROR));
            if (test == 3) {
                CHECK(!iovd_surface_release(f) && connections);
                CHECK(!iovd_decode(d, &p, &f) && !iovd_surface_release(f));
            } else {
                CHECK(iovd_surface_release(f) == IOVD_IO_ERROR && !connections);
            }
            iovd_close(d);
        }
        CHECK(!connections && releases == outputs && destroys == 1);
    }
}

static void streams(void)
{
    struct iovd_sample sample = {cfg, {idr, sizeof(idr), 21, &picture, 0},
                                 {2, 4, 6, 8, {IOVD_RANGE_LIMITED, IOVD_BT709, 1, 1, 1}}};
    struct iovd_view view;
    struct iovd_frame frame;
    iovd_stream *s;
    iovd_surface *a, *b;
    float rows[3][4];
    uint8_t pixels[56 * 52 * 3 / 2];
    reset(MIXED);
    CHECK(!iovd_stream_create(IOVD_AUTO, &s));
    CHECK(!iovd_stream_decode(s, &sample, &a));
    CHECK(!strcmp(iovd_stream_device(s)->name, "Second") && !legacy_opens);
    CHECK(!iovd_surface_view(a, &view));
    CHECK(view.width == 56 && view.height == 52 && view.stride == 64);
    CHECK(view.y[0] == 4 && view.uv[0] == 68 && view.uv[1] == 69);
    CHECK(view.texcoords[0] == 2.f / 64 && view.texcoords[3] == 56.f / 64);
    CHECK(!iovd_frame_init(&frame, IOVD_PIX_I420, 56, 52, pixels, sizeof(pixels)));
    CHECK(!iovd_surface_copy(a, &frame));
    CHECK(pixels[0] == 4 && pixels[56 * 52] == 68 && frame.planes[2].data[0] == 69);
    CHECK(!iovd_color_transform(&view.color, rows));
    for (unsigned i = 0; i < 3; ++i) {
        float black = (16 * rows[i][0] + 128 * (rows[i][1] + rows[i][2])) / 255 + rows[i][3];
        float white = black + 219 * rows[i][0] / 255;
        CHECK(black > -0.00001f && black < 0.00001f && white > .99999f && white < 1.00001f);
    }
    CHECK(rows[0][2] > 1.79f && rows[0][2] < 1.8f);
    sample.metadata.left = 3;
    CHECK(iovd_stream_decode(s, &sample, &b) == IOVD_INVALID && !b);
    sample.metadata.left = 0;
    sample.metadata.color.range = IOVD_RANGE_FULL;
    sample.metadata.color.matrix = IOVD_SMPTE170M;
    CHECK(!iovd_stream_decode(s, &sample, &b) && creates == 1);
    CHECK(!iovd_surface_view(b, &view) && view.width == 58);
    CHECK(!iovd_color_transform(&view.color, rows));
    CHECK(rows[0][0] == 1 && rows[0][2] > 1.401f && rows[0][2] < 1.403f);
    view.color.range = IOVD_RANGE_UNKNOWN;
    CHECK(iovd_color_transform(&view.color, rows) == IOVD_UNSUPPORTED);
    iovd_surface_release(b);
    sample.config.level_idc = 31;
    const uint8_t predicted[] = {0, 0, 0, 1, 0x41, 1};
    sample.packet.data = predicted;
    CHECK(iovd_stream_decode(s, &sample, &b) == IOVD_NEED_IDR && !destroys);
    sample.packet.data = idr;
    CHECK(!iovd_stream_decode(s, &sample, &b) && creates == 2 && destroys == 1);
    iovd_stream_close(s);
    CHECK(!iovd_surface_view(a, &view) && view.color.matrix == IOVD_BT709);
    CHECK(!iovd_surface_release(a) && !iovd_surface_release(b));

    reset(NORMAL);
    sample.config = cfg;
    iovd_async *q;
    CHECK(iovd_async_create(IOVD_CPU, 0, &q) == IOVD_INVALID);
    CHECK(!iovd_async_create(IOVD_AUTO, 2, &q));
    CHECK(iovd_receive(q, 0, &a) == IOVD_AGAIN && !a);
    struct iovd_h264_picture tmp = picture;
    uint8_t data[sizeof(idr)];
    memcpy(data, idr, sizeof(data));
    sample.packet.picture = &tmp;
    sample.packet.data = data;
    CHECK(!iovd_submit(q, &sample));
    sample.packet.pts = 22;
    CHECK(!iovd_submit(q, &sample) && iovd_submit(q, &sample) == IOVD_AGAIN);
    tmp.version = 0;
    data[0] = 2;
    CHECK(!iovd_receive(q, 1, &a) && iovd_surface_info_get(a)->pts == 21);
    CHECK(!iovd_receive(q, 1, &b) && iovd_surface_info_get(b)->pts == 22);
    CHECK(!iovd_async_close(q) && !connections);
    CHECK(!iovd_surface_release(a) && !iovd_surface_release(b));

    reset(LEGACY);
    gpu = 1;
    pack_result = PACK_OK;
    sample.packet.data = idr;
    sample.packet.picture = &picture;
    CHECK(!iovd_async_create(IOVD_AUTO, 2, &q));
    CHECK(!iovd_submit(q, &sample) && !iovd_submit(q, &sample));
    CHECK(!iovd_receive(q, 1, &a) && iovd_surface_retain(a) == a);
    CHECK(!iovd_surface_release(a) && iovd_async_close(q) == IOVD_IN_USE);
    CHECK(iovd_receive(q, 1, &b) == IOVD_IN_USE && !b);
    CHECK(!iovd_surface_release(a) && !iovd_receive(q, 1, &b));
    CHECK(!iovd_surface_release(b) && !iovd_async_close(q));
    CHECK(outputs == 2 && outputs == releases && !connections);
}

static void packet_api(void)
{
    const uint8_t invalid[] = {1, 66, 0, 30, 255, 225, 0, 32};
    const uint8_t truncated[] = {0, 0, 0, 1, 0x67};
    iovd_video *video;
    iovd_surface *surface;
    reset(PACKET);
    cfg.max_num_ref_frames = 1;
    CHECK(!iovd_video_open(IOVD_CODEC_H264, avcc64, sizeof(avcc64), &video));
    CHECK(!iovd_video_send(video, slice64, sizeof(slice64), -123));
    CHECK(iovd_video_send(video, slice64, sizeof(slice64), 0) == IOVD_AGAIN);
    CHECK(!iovd_video_receive(video, &surface));
    CHECK(iovd_surface_info_get(surface)->pts == -123 && iovd_surface_nv12(surface)[64] == 1);
    CHECK(!iovd_video_drain(video));
    iovd_video_flush(video);
    CHECK(!connections && !mappings);
    iovd_video_close(video);
    CHECK(!iovd_surface_release(surface));
    cfg.max_num_ref_frames = 0;
    CHECK(!iovd_software_codecs());
    CHECK(iovd_video_open(IOVD_CODEC_HEVC, NULL, 0, &video) == IOVD_UNSUPPORTED && !video);
    CHECK(iovd_video_open(IOVD_CODEC_MPEG2, NULL, 0, &video) == IOVD_UNSUPPORTED);
    CHECK(iovd_video_open(IOVD_CODEC_H264, invalid, sizeof(invalid), &video) == IOVD_INVALID);
    CHECK(!iovd_video_open(IOVD_CODEC_H264, NULL, 0, &video));
    CHECK(iovd_video_receive(video, &surface) == IOVD_AGAIN && !surface);
    CHECK(iovd_video_send(video, truncated, sizeof(truncated), 0) == IOVD_INVALID);
    CHECK(iovd_video_send(video, idr, sizeof(idr), 0) == IOVD_INVALID);
    CHECK(!iovd_video_drain(video));
    CHECK(iovd_video_receive(video, &surface) == IOVD_END && !surface);
    CHECK(iovd_video_drain(video) == IOVD_END);
    iovd_video_flush(video);
    CHECK(iovd_video_receive(video, &surface) == IOVD_AGAIN);
    iovd_video_close(video);
}

int main(void)
{
    CHECK(iovd_api_version() == IOVD_API_VERSION);
    CHECK(!strcmp(iovd_library_version(), IOVD_LIBRARY_VERSION));
    CHECK(sizeof(struct iovd_caps) == 128 && sizeof(struct iovd_h264_config) == 56);
    CHECK(sizeof(struct iovd_h264_picture) == 516 && offsetof(struct iovd_decode, picture) == 32);
    CHECK(IOVD_CLIENT_TYPE == 0x696f7664u && IOVD_MAGIC == 0x494f5644u);
    cfg.version = 1;
    cfg.profile_idc = 66;
    cfg.level_idc = 30;
    cfg.coded_width = cfg.coded_height = 64;
    cfg.chroma_format_idc = cfg.frame_mbs_only_flag = 1;
    picture.version = 1;
    picture.sps_info_flags = IOVD_SPS_FRAME_ONLY;
    caps.version = 1;
    caps.bytes = 128;
    caps.magic = IOVD_MAGIC;
    caps.flags = IOVD_READY;
    caps.codec_mask = IOVD_CODEC_H264;
    caps.output_mask = IOVD_OUTPUT_NV12;
    caps.max_width = 4096;
    caps.max_height = 2304;
    caps.max_refs = 16;
    caps.profile_mask = 7;
    caps.level_mask = 0x7fff;
    caps.max_upload_bytes = sizeof(upload);
    caps.max_sessions = 4;
    caps.max_inflight = 1;
    caps.output_slots = 2;

    CHECK(!iovd_valid_caps(&caps, 127));
    CHECK(iovd_supports_h264(&caps, &cfg));
    cfg.level_idc = 9;
    CHECK(!iovd_supports_h264(&caps, &cfg));
    cfg.level_idc = 30;
    cfg.coded_width = 65;
    CHECK(!iovd_supports_h264(&caps, &cfg));
    cfg.coded_width = 64;
    cfg.bit_depth_luma_minus8 = 2;
    CHECK(!iovd_supports_h264(&caps, &cfg));
    cfg.bit_depth_luma_minus8 = 0;
    reset(SECOND_DEVICE);
    CHECK(!iovd_enumerate(count, NULL) && visits == 2 && !creates);
    expect_open(NONE, IOVD_UNSUPPORTED);
    expect_open(ACCESS_FAILED, IOVD_IO_ERROR);
    expect_open(SECOND_DEVICE, IOVD_OK);
    expect_open(RETRY, IOVD_OK);
    CHECK(waits == 2);
    expect_open(STUCK, IOVD_IN_USE);
    CHECK(waits == 100);
    expect_open(BUSY, IOVD_IN_USE);
    expect_open(UNSUPPORTED_PROFILE, IOVD_UNSUPPORTED);
    expect_open(CREATE_FAILED, IOVD_IN_USE);
    for (int test = INVALID_MAGIC; test <= INVALID_LENGTH; ++test)
        expect_open(test, IOVD_BAD_REPLY);
    for (int test = OVERLAP; test <= SHORT_MAP; ++test)
        expect_open(test, IOVD_BAD_REPLY);
    expect_open(MAP_FAILED, IOVD_IO_ERROR);
    packet_api();
    streams();
    surfaces();
    layouts();
    decode(NORMAL);
    decode(LEGACY);
    decode(DECODE_BUSY);
    decode(BAD_SEQUENCE);
    decode(BAD_SLOT);
    decode(BAD_OUTPUT);
    decode(RELEASE_FAILED);
    puts("ABI, discovery, session and frame layout checks passed");
    return 0;
}
