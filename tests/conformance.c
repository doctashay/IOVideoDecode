#include "transport.h"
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
    ACCESS_FAILED
};
static enum scenario mode;
static unsigned legacy_opens, connections, mappings, creates, destroys;
static unsigned outputs, releases, queries, waits, visits;
static uint8_t upload[4096], frames[2][80 * 96];
static const uint8_t idr[] = {0, 0, 0, 1, 0x65, 1};
static struct iovd_h264_config cfg;
static struct iovd_h264_picture picture;
static struct iovd_caps caps;

static void reset(enum scenario test)
{
    CHECK(connections == 0 && mappings == 0);
    mode = test;
    legacy_opens = creates = destroys = outputs = releases = queries = waits = visits = 0;
}

int transport_list(iovd_visit visit, void *ctx)
{
    if (!visit(1, "First", ctx) && mode == SECOND_DEVICE)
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
        if (mode == LEGACY)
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
        CHECK(n == 96 && m == 128 && req->bytes == n && !req->flags);
        CHECK(req->version == 1 && !memcmp(&req->config, &cfg, sizeof(cfg)));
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
        s->output_slots = 2;
        s->upload_memory_type = IOVD_UPLOAD;
        s->output0_memory_type = IOVD_OUTPUT0;
        s->output1_memory_type = IOVD_OUTPUT1;
        return IOVD_OK;
    }
    case IOVD_DECODE_H264: {
        const struct iovd_decode *req = in;
        struct iovd_output *o = out;
        CHECK(n == 548 && m == 128 && req->bytes == n && req->version == 1);
        CHECK(req->session.low == 42 && req->request_sequence == outputs + 1);
        CHECK(mappings == 3 && req->bitstream_bytes == sizeof(idr));
        CHECK(!memcmp(upload, idr, sizeof(idr)));
        if (mode == DECODE_BUSY)
            return IOVD_IN_USE;
        o->version = 1;
        o->bytes = m;
        o->session.low = 42;
        o->slot = outputs % 2;
        for (unsigned i = 0; i < 96; ++i)
            memset(frames[o->slot] + 80 * i, i + outputs, 64);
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
                CHECK(nv12[j] == j / 64 + i);
        } else {
            CHECK(rc == (mode == RELEASE_FAILED ? IOVD_IO_ERROR : IOVD_BAD_REPLY));
            CHECK(!connections && !mappings);
            break;
        }
    }
    iovd_close(d);
    CHECK(destroys == 1 && !connections && !mappings);
}

static void count(const struct iovd_device *d, void *unused)
{
    (void)unused;
    CHECK(d->client_type == IOVD_CLIENT_TYPE && d->caps.flags & IOVD_READY);
    ++visits;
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
    decode(NORMAL);
    decode(LEGACY);
    decode(DECODE_BUSY);
    decode(BAD_SEQUENCE);
    decode(BAD_SLOT);
    decode(BAD_OUTPUT);
    decode(RELEASE_FAILED);
    puts("ABI, discovery, session and NV12 checks passed");
    return 0;
}
