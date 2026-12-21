#include "transport.h"
#include <stdlib.h>
#include <string.h>

const char *iovd_library_version(void) { return IOVD_LIBRARY_VERSION; }

uint32_t iovd_api_version(void) { return IOVD_API_VERSION; }

struct iovd_decoder {
    struct iovd_device device;
    struct iovd_session session;
    iovd_handle port;
    void *maps[3];
    uint32_t sequence;
    uint32_t refs;
    int created;
};

static const uint32_t memory_types[] = {IOVD_UPLOAD, IOVD_OUTPUT0, IOVD_OUTPUT1};

static int zero(const uint32_t *p, unsigned n)
{
    while (n--)
        if (*p++)
            return 0;
    return 1;
}

#define HEADER_OK(v)                                                                               \
    ((v).version == IOVD_VERSION && (v).bytes == sizeof(v) &&                                      \
     zero((v).reserved, sizeof((v).reserved) / sizeof(uint32_t)))

/* Legacy capability bits have different meanings from the public flags. */
enum { LEGACY_READY = 1, LEGACY_PRODUCTION = 2, LEGACY_BUSY = 8, LEGACY_CONTENTION = 4 };

static int legacy_query(iovd_handle port, struct iovd_caps *caps)
{
    struct {
        uint32_t version, bytes, flags, reason;
        uint32_t width, height, refs, profiles, levels;
        uint32_t upload, sessions, inflight, slots, vram, cpu, reserved[17];
    } q = {0};
    int rc = transport_call(port, IOVD_QUERY, NULL, 0, &q, sizeof(q));
    if (rc)
        return rc;
    if (!HEADER_OK(q) || (q.flags & ~31u))
        return IOVD_BAD_REPLY;
    caps->magic = IOVD_MAGIC;
    caps->version = IOVD_VERSION;
    caps->bytes = sizeof(*caps);
    if (q.flags == LEGACY_BUSY && q.reason == LEGACY_CONTENTION) {
        caps->flags = IOVD_RETRY;
    } else if (!q.reason && (q.flags & LEGACY_READY) && (q.flags & LEGACY_PRODUCTION)) {
        caps->flags = IOVD_READY | ((q.flags & LEGACY_BUSY) ? IOVD_BUSY : 0);
        caps->codec_mask = IOVD_CODEC_H264;
        caps->output_mask = IOVD_OUTPUT_NV12;
        caps->max_width = q.width;
        caps->max_height = q.height;
        caps->max_refs = q.refs;
        caps->profile_mask = q.profiles;
        caps->level_mask = q.levels;
        caps->max_upload_bytes = q.upload;
        caps->max_sessions = q.sessions;
        caps->max_inflight = q.inflight;
        caps->output_slots = q.slots;
    }
    return IOVD_OK;
}

static int query(iovd_handle port, struct iovd_device *device)
{
    struct iovd_caps *c = &device->caps;
    for (unsigned attempt = 0;; ++attempt) {
        memset(c, 0, sizeof(*c));
        int rc = device->client_type == IOVD_CLIENT_TYPE
                     ? transport_call(port, IOVD_QUERY, NULL, 0, c, sizeof(*c))
                     : legacy_query(port, c);
        if (rc)
            return rc;
        if (!iovd_valid_caps(c, sizeof(*c)))
            return IOVD_BAD_REPLY;
        if (c->flags != IOVD_RETRY || attempt == 100)
            return IOVD_OK;
        transport_wait();
    }
}

static int valid_config(const struct iovd_h264_config *c)
{
    return c && c->version == IOVD_VERSION && zero(c->reserved, 3) && c->coded_width &&
           c->coded_height && !((c->coded_width | c->coded_height) & 15) &&
           c->frame_mbs_only_flag == 1 && !c->mb_adaptive_frame_field_flag &&
           c->chroma_format_idc == 1 && !c->bit_depth_luma_minus8 && !c->bit_depth_chroma_minus8 &&
           c->max_num_ref_frames <= 16;
}

int iovd_supports_h264(const struct iovd_caps *caps, const struct iovd_h264_config *c)
{
    static const uint8_t levels[] = {10, 11, 12, 13, 20, 21, 22, 30, 31, 32, 40, 41, 42, 50, 51};
    if (!valid_config(c) || !iovd_valid_caps(caps, sizeof(*caps)) || !(caps->flags & IOVD_READY) ||
        c->coded_width > caps->max_width || c->coded_height > caps->max_height ||
        c->max_num_ref_frames > caps->max_refs)
        return 0;
    unsigned profile = c->profile_idc == 66    ? IOVD_PROFILE_BASELINE
                       : c->profile_idc == 77  ? IOVD_PROFILE_MAIN
                       : c->profile_idc == 100 ? IOVD_PROFILE_HIGH
                                               : 0;
    if (!(caps->profile_mask & profile))
        return 0;
    for (unsigned i = 0; i < sizeof(levels); ++i)
        if (levels[i] == c->level_idc)
            return !!(caps->level_mask & (1u << i));
    return 0;
}

static int valid_session(const struct iovd_session *s, const struct iovd_h264_config *c,
                         const struct iovd_caps *caps)
{
    uint32_t w = c->coded_width, h = c->coded_height;
    if (!HEADER_OK(*s) || (!s->session.high && !s->session.low) || s->coded_width != w ||
        s->coded_height != h || s->format != IOVD_FORMAT_NV12 || s->y_stride < w ||
        s->uv_stride < w || !s->upload_bytes || s->upload_bytes > caps->max_upload_bytes ||
        s->output_slots != IOVD_OUTPUT_SLOTS || s->upload_memory_type != IOVD_UPLOAD ||
        s->output0_memory_type != IOVD_OUTPUT0 || s->output1_memory_type != IOVD_OUTPUT1)
        return 0;
    uint64_t y_end = s->y_offset + (uint64_t)s->y_stride * (h - 1) + w;
    uint64_t uv_end = s->uv_offset + (uint64_t)s->uv_stride * (h / 2 - 1) + w;
    return y_end <= s->output_bytes && uv_end <= s->output_bytes &&
           (y_end <= s->uv_offset || uv_end <= s->y_offset);
}

static void disconnect(iovd_decoder *d)
{
    if (!d->port)
        return;
    for (int i = 2; i >= 0; --i)
        if (d->maps[i])
            transport_unmap(d->port, memory_types[i], d->maps[i]);
    if (d->created) {
        struct iovd_destroy req = {0};
        req.version = IOVD_VERSION;
        req.bytes = sizeof(req);
        req.session = d->session.session;
        transport_call(d->port, IOVD_DESTROY, &req, sizeof(req), NULL, 0);
    }
    transport_close(d->port);
    d->port = 0;
}

static int create(iovd_decoder *d, const struct iovd_h264_config *config)
{
    struct iovd_create req = {0};
    struct iovd_session *s = &d->session;
    req.version = IOVD_VERSION;
    req.bytes = sizeof(req);
    req.config = *config;
    int rc = transport_call(d->port, IOVD_CREATE_H264, &req, sizeof(req), s, sizeof(*s));
    if (rc)
        return rc;
    if (!valid_session(s, config, &d->device.caps))
        return IOVD_BAD_REPLY;
    d->created = 1;
    for (unsigned i = 0; i < 3; ++i) {
        size_t length = 0;
        size_t needed = i ? s->output_bytes : s->upload_bytes;
        rc = transport_map(d->port, memory_types[i], i != 0, &d->maps[i], &length);
        if (rc)
            return rc;
        if (!d->maps[i] || length < needed || (uintptr_t)d->maps[i] > UINTPTR_MAX - length)
            return IOVD_BAD_REPLY;
    }
    d->sequence = 1;
    d->refs = config->max_num_ref_frames;
    return IOVD_OK;
}

struct search {
    iovd_device_callback callback;
    void *context;
    const struct iovd_h264_config *config;
    iovd_decoder *decoder;
    int error;
    unsigned found;
};

static int visit(iovd_handle service, const char *name, void *opaque)
{
    struct search *search = opaque;
    iovd_decoder *d = search->decoder;
    memset(d, 0, sizeof(*d));
    size_t length = strlen(name);
    if (length >= sizeof(d->device.name))
        length = sizeof(d->device.name) - 1;
    memcpy(d->device.name, name, length);
    d->device.client_type = IOVD_CLIENT_TYPE;
    int rc = transport_open(service, d->device.client_type, &d->port);
    if (rc == IOVD_UNSUPPORTED) {
        d->device.client_type = IOVD_LEGACY_TYPE;
        rc = transport_open(service, d->device.client_type, &d->port);
    }
    if (!rc)
        rc = query(d->port, &d->device);
    if (!rc && search->callback) {
        search->callback(&d->device, search->context);
        search->found++;
    } else if (!rc) {
        const struct iovd_caps *c = &d->device.caps;
        if (c->flags == IOVD_RETRY)
            rc = IOVD_IN_USE;
        else if (!iovd_supports_h264(c, search->config))
            rc = IOVD_UNSUPPORTED;
        else if (c->flags & IOVD_BUSY)
            rc = IOVD_IN_USE;
        else
            rc = create(d, search->config);
        if (!rc)
            return 1;
    }
    if (rc && rc != IOVD_UNSUPPORTED)
        search->error = rc;
    disconnect(d);
    return 0;
}

int iovd_enumerate(iovd_device_callback callback, void *context)
{
    if (!callback)
        return IOVD_INVALID;
    iovd_decoder d;
    struct search search = {callback, context, NULL, &d, IOVD_UNSUPPORTED, 0};
    int rc = transport_list(visit, &search);
    return rc ? rc : search.found ? IOVD_OK : search.error;
}

int iovd_open_h264(const struct iovd_h264_config *config, iovd_decoder **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!valid_config(config))
        return IOVD_INVALID;
    iovd_decoder *d = calloc(1, sizeof(*d));
    if (!d)
        return IOVD_NO_MEMORY;
    struct search search = {NULL, NULL, config, d, IOVD_UNSUPPORTED, 0};
    int rc = transport_list(visit, &search);
    if (rc || !d->port) {
        iovd_close(d);
        return rc ? rc : search.error;
    }
    *out = d;
    return IOVD_OK;
}

const struct iovd_device *iovd_get_device(const iovd_decoder *d) { return d ? &d->device : NULL; }

void iovd_close(iovd_decoder *d)
{
    if (d)
        disconnect(d);
    free(d);
}

const char *iovd_strerror(int code)
{
    switch (code) {
    case IOVD_OK:
        return "success";
    case IOVD_INVALID:
        return "invalid argument";
    case IOVD_UNSUPPORTED:
        return "no compatible decoder";
    case IOVD_IN_USE:
        return "decoder busy";
    case IOVD_IO_ERROR:
        return "driver error";
    case IOVD_BAD_REPLY:
        return "invalid driver response";
    case IOVD_NO_MEMORY:
        return "out of memory";
    default:
        return "unknown error";
    }
}

static int valid_output(const struct iovd_output *o, const iovd_decoder *d)
{
    const struct iovd_session *s = &d->session;
    return HEADER_OK(*o) && o->session.high == s->session.high &&
           o->session.low == s->session.low && o->request_sequence == d->sequence &&
           o->output_sequence == d->sequence && o->slot < IOVD_OUTPUT_SLOTS && !o->flags &&
           o->coded_width == s->coded_width && o->coded_height == s->coded_height &&
           o->format == s->format && o->y_stride == s->y_stride && o->uv_stride == s->uv_stride &&
           o->y_offset == s->y_offset && o->uv_offset == s->uv_offset &&
           o->output_bytes == s->output_bytes;
}

int iovd_decode_h264(iovd_decoder *d, const struct iovd_h264_picture *picture, const void *annex_b,
                     size_t bytes, void *nv12, size_t capacity)
{
    if (!d || !d->port || !picture || !annex_b || !nv12 || d->sequence == UINT32_MAX)
        return IOVD_INVALID;
    const struct iovd_session *s = &d->session;
    uint32_t w = s->coded_width, h = s->coded_height;
    const uint8_t *nal = annex_b;
    if (picture->version != IOVD_VERSION || !zero(picture->reserved, 4) ||
        picture->reference_count > d->refs || picture->field_pic_flag ||
        picture->bottom_field_flag || bytes < 5 || bytes > s->upload_bytes ||
        capacity < (uint64_t)w * h * 3 / 2 || nal[0] || nal[1] || nal[2] || nal[3] != 1 ||
        (nal[4] & 0x80) || ((nal[4] & 31) != 5 && (nal[4] & 31) != 1) ||
        (d->sequence == 1 && ((nal[4] & 31) != 5 || picture->reference_count)))
        return IOVD_INVALID;

    struct iovd_decode req = {0};
    struct iovd_output out = {0};
    req.version = IOVD_VERSION;
    req.bytes = sizeof(req);
    req.session = s->session;
    req.request_sequence = d->sequence;
    req.bitstream_bytes = (uint32_t)bytes;
    req.picture = *picture;
    memcpy(d->maps[0], annex_b, bytes);
    int rc = transport_call(d->port, IOVD_DECODE_H264, &req, sizeof(req), &out, sizeof(out));
    if (rc == IOVD_IN_USE)
        return rc;
    if (rc || !valid_output(&out, d)) {
        disconnect(d);
        return rc ? rc : IOVD_BAD_REPLY;
    }

    const uint8_t *src = d->maps[out.slot + 1];
    uint8_t *dst = nv12;
    for (uint32_t y = 0; y < h; ++y)
        memcpy(dst + y * w, src + s->y_offset + y * s->y_stride, w);
    dst += w * h;
    for (uint32_t y = 0; y < h / 2; ++y)
        memcpy(dst + y * w, src + s->uv_offset + y * s->uv_stride, w);

    struct iovd_release rel = {0};
    rel.version = IOVD_VERSION;
    rel.bytes = sizeof(rel);
    rel.session = s->session;
    rel.slot = out.slot;
    rel.output_sequence = out.output_sequence;
    rc = transport_call(d->port, IOVD_RELEASE, &rel, sizeof(rel), NULL, 0);
    if (rc) {
        disconnect(d);
        return IOVD_IO_ERROR;
    }
    ++d->sequence;
    return IOVD_OK;
}
