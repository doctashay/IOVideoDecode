#include "transport.h"
#include "gpu.h"
#include "stream.h"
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
    int created, gpu, held, closing, quarantined;
};

struct iovd_surface {
    struct iovd_surface_info info;
    iovd_decoder *owner;
    uint8_t *pixels;
    uint32_t refs, token[8];
    int imported, pending;
    struct iovd_metadata metadata;
    void (*released)(void *);
    void *context;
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

static int legacy_query(iovd_handle port, struct iovd_caps *caps, int *gpu)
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
        *gpu = !!(q.flags & RDN_GPU_CAP);
        caps->codec_mask = IOVD_CODEC_H264;
        caps->output_mask = IOVD_OUTPUT_NV12 | (*gpu ? IOVD_OUTPUT_RDN_GPU : 0);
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

static int query(iovd_handle port, struct iovd_device *device, int *gpu)
{
    struct iovd_caps *c = &device->caps;
    for (unsigned attempt = 0;; ++attempt) {
        memset(c, 0, sizeof(*c));
        int rc = device->client_type == IOVD_CLIENT_TYPE
                     ? transport_call(port, IOVD_QUERY, NULL, 0, c, sizeof(*c))
                     : legacy_query(port, c, gpu);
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
                         const struct iovd_caps *caps, int gpu)
{
    uint32_t w = c->coded_width, h = c->coded_height;
    if (!HEADER_OK(*s) || (!s->session.high && !s->session.low) || s->coded_width != w ||
        s->coded_height != h || s->format != IOVD_FORMAT_NV12 || s->y_stride < w ||
        s->uv_stride < w || !s->upload_bytes || s->upload_bytes > caps->max_upload_bytes ||
        s->output_slots != (gpu ? 0u : IOVD_OUTPUT_SLOTS) || s->upload_memory_type != IOVD_UPLOAD ||
        s->output0_memory_type != (gpu ? 0u : IOVD_OUTPUT0) ||
        s->output1_memory_type != (gpu ? 0u : IOVD_OUTPUT1))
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
    req.flags = d->gpu ? RDN_GPU_CREATE : 0;
    int rc = transport_call(d->port, IOVD_CREATE_H264, &req, sizeof(req), s, sizeof(*s));
    if (rc)
        return rc;
    if (!valid_session(s, config, &d->device.caps, d->gpu))
        return IOVD_BAD_REPLY;
    d->created = 1;
    for (unsigned i = 0; i < (d->gpu ? 1 : 3); ++i) {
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
    uint32_t storage;
    int native_first, deferred;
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
        if (search->native_first) {
            search->deferred = 1;
            return 0;
        }
        d->device.client_type = IOVD_LEGACY_TYPE;
        rc = transport_open(service, d->device.client_type, &d->port);
    }
    if (!rc)
        rc = query(d->port, &d->device, &d->gpu);
    if (!rc && search->callback) {
        search->callback(&d->device, search->context);
        search->found++;
    } else if (!rc) {
        const struct iovd_caps *c = &d->device.caps;
        if (c->flags == IOVD_RETRY)
            rc = IOVD_IN_USE;
        else if (!iovd_supports_h264(c, search->config))
            rc = IOVD_UNSUPPORTED;
        else if (search->storage == IOVD_GPU && !d->gpu)
            rc = IOVD_UNSUPPORTED;
        else if (c->flags & IOVD_BUSY)
            rc = IOVD_IN_USE;
        else {
            d->gpu = search->storage == IOVD_GPU;
            rc = create(d, search->config);
        }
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
    return iovd_open(config, IOVD_CPU, out);
}

int iovd_gl_available(void) { return gpu_pack_current(NULL) == PACK_OK; }

uint32_t iovd_storage_mode(const iovd_decoder *d)
{
    return !d ? IOVD_AUTO : d->gpu ? IOVD_GPU : IOVD_CPU;
}

static int open_selected(const struct iovd_h264_config *config, uint32_t storage,
                         int prefer_gpu, iovd_decoder **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!valid_config(config) || storage > IOVD_GPU)
        return IOVD_INVALID;
    if (storage == IOVD_AUTO && prefer_gpu) {
        int status = open_selected(config, IOVD_GPU, 0, out);
        if (status != IOVD_UNSUPPORTED && status != IOVD_IN_USE)
            return status;
    }
    iovd_decoder *d = calloc(1, sizeof(*d));
    if (!d)
        return IOVD_NO_MEMORY;
    struct search search = {NULL, NULL, config, d, IOVD_UNSUPPORTED, 0, storage};
    search.native_first = storage == IOVD_AUTO;
    int rc = transport_list(visit, &search);
    if (!rc && !d->port && search.deferred) {
        search.native_first = 0;
        rc = transport_list(visit, &search);
    }
    if (rc || !d->port) {
        iovd_close(d);
        return rc ? rc : search.error;
    }
    *out = d;
    return IOVD_OK;
}

int iovd_open(const struct iovd_h264_config *config, uint32_t storage, iovd_decoder **out)
{
    return open_selected(config, storage, storage == IOVD_AUTO && iovd_gl_available(), out);
}

const struct iovd_device *iovd_get_device(const iovd_decoder *d) { return d ? &d->device : NULL; }

void iovd_close(iovd_decoder *d)
{
    if (d && d->held) {
        d->closing = 1;
        return;
    }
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
    case IOVD_NEED_IDR:
        return "stream requires an IDR";
    case IOVD_END:
        return "end of stream";
    case IOVD_AGAIN:
        return "queue would block";
    case IOVD_GPU_PENDING:
        return "GPU completion unknown";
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

static unsigned plane_count(uint32_t format)
{
    switch (format) {
    case IOVD_PIX_Y8:
        return 1;
    case IOVD_PIX_NV12:
    case IOVD_PIX_NV21:
        return 2;
    case IOVD_PIX_I420:
    case IOVD_PIX_YV12:
        return 3;
    default:
        return 0;
    }
}

int iovd_frame_init(struct iovd_frame *frame, uint32_t format, uint32_t width, uint32_t height,
                    void *buffer, size_t capacity)
{
    unsigned count = plane_count(format);
    if (!frame || !buffer || !count || !width || !height || ((width | height) & 1) ||
        width > capacity / height || capacity > UINTPTR_MAX - (uintptr_t)buffer)
        return IOVD_INVALID;
    size_t luma = (size_t)width * height;
    if (count > 1 && capacity - luma < luma / 2)
        return IOVD_INVALID;
    struct iovd_frame result = {format, {{buffer, width, luma}}};
    if (count > 1) {
        size_t stride = width / (count - 1), size = stride * (height / 2);
        for (unsigned i = 1; i < count; ++i)
            result.planes[i] = (struct iovd_plane){(uint8_t *)buffer + luma + (i - 1) * size,
                                                  stride, size};
    }
    *frame = result;
    return IOVD_OK;
}

static int valid_frame(const struct iovd_frame *frame, uint32_t w, uint32_t h)
{
    unsigned count = frame ? plane_count(frame->format) : 0;
    uintptr_t start[3], end[3];
    for (unsigned i = 0; i < count; ++i) {
        const struct iovd_plane *p = &frame->planes[i];
        size_t width = i && count == 3 ? w / 2 : w;
        size_t rows = i ? h / 2 : h;
        start[i] = (uintptr_t)p->data;
        if (!p->data || p->stride < width || p->capacity < width ||
            p->capacity > UINTPTR_MAX - start[i] ||
            rows - 1 > (p->capacity - width) / p->stride)
            return 0;
        end[i] = start[i] + (rows - 1) * p->stride + width;
        for (unsigned j = 0; j < i; ++j)
            if (start[i] < end[j] && start[j] < end[i])
                return 0;
    }
    return count != 0;
}

static void copy_frame(const struct iovd_frame *frame, const struct iovd_session *s,
                       const uint8_t *src)
{
    const struct iovd_plane *p = frame->planes;
    size_t w = s->coded_width, h = s->coded_height;
    for (size_t y = 0; y < h; ++y)
        memcpy(p[0].data + y * p[0].stride, src + s->y_offset + y * s->y_stride, w);
    if (frame->format == IOVD_PIX_Y8)
        return;
    for (size_t y = 0; y < h / 2; ++y) {
        const uint8_t *uv = src + s->uv_offset + y * s->uv_stride;
        uint8_t *first = p[1].data + y * p[1].stride;
        if (frame->format == IOVD_PIX_NV12) {
            memcpy(first, uv, w);
        } else if (frame->format == IOVD_PIX_NV21) {
            for (size_t x = 0; x < w; x += 2) {
                first[x] = uv[x + 1];
                first[x + 1] = uv[x];
            }
        } else {
            uint8_t *second = p[2].data + y * p[2].stride;
            uint8_t *u = frame->format == IOVD_PIX_I420 ? first : second;
            uint8_t *v = frame->format == IOVD_PIX_I420 ? second : first;
            for (size_t x = 0; x < w / 2; ++x) {
                u[x] = uv[2 * x];
                v[x] = uv[2 * x + 1];
            }
        }
    }
}

int iovd_decode_h264(iovd_decoder *d, const struct iovd_h264_picture *picture, const void *annex_b,
                     size_t bytes, void *nv12, size_t capacity)
{
    struct iovd_frame frame;
    if (!d || iovd_frame_init(&frame, IOVD_PIX_NV12, d->session.coded_width,
                              d->session.coded_height, nv12, capacity))
        return IOVD_INVALID;
    return iovd_decode_h264_into(d, picture, annex_b, bytes, &frame);
}

static int submit(iovd_decoder *d, const struct iovd_h264_picture *picture,
                  const void *annex_b, size_t bytes, const struct iovd_frame *frame,
                  iovd_surface *surface)
{
    if (!d || !d->port || !picture || !annex_b || d->sequence == UINT32_MAX)
        return IOVD_INVALID;
    const struct iovd_session *s = &d->session;
    if (d->closing || (d->gpu && !surface))
        return IOVD_INVALID;
    if (d->held)
        return IOVD_IN_USE;
    if (!d->gpu && !valid_frame(frame, s->coded_width, s->coded_height))
        return IOVD_INVALID;
    const uint8_t *nal = annex_b;
    if (picture->version != IOVD_VERSION || !zero(picture->reserved, 4) ||
        picture->reference_count > d->refs || picture->field_pic_flag ||
        picture->bottom_field_flag || bytes < 5 || bytes > s->upload_bytes ||
        nal[0] || nal[1] || nal[2] || nal[3] != 1 ||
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
    if (annex_b != d->maps[0])
        memcpy(d->maps[0], annex_b, bytes);
    if (d->gpu) {
        struct gpu_output gpu = {0};
        int status = transport_call(d->port, RDN_GPU_DECODE, &req, sizeof(req), &gpu, sizeof(gpu));
        if (status == IOVD_IN_USE)
            return status;
        if (status || !HEADER_OK(gpu) || gpu.sequence != d->sequence ||
            gpu.width != s->coded_width || gpu.height != s->coded_height ||
            gpu.layout != RDN_FIELD_NV12 || zero(gpu.token, 8)) {
            disconnect(d);
            return status ? status : IOVD_BAD_REPLY;
        }
        memcpy(surface->token, gpu.token, sizeof(gpu.token));
        surface->owner = d;
        d->held = 1;
        ++d->sequence;
        return IOVD_OK;
    }
    int rc = transport_call(d->port, IOVD_DECODE_H264, &req, sizeof(req), &out, sizeof(out));
    if (rc == IOVD_IN_USE)
        return rc;
    if (rc || !valid_output(&out, d)) {
        disconnect(d);
        return rc ? rc : IOVD_BAD_REPLY;
    }

    copy_frame(frame, s, d->maps[out.slot + 1]);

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

int iovd_decode_h264_into(iovd_decoder *d, const struct iovd_h264_picture *picture,
                          const void *annex_b, size_t bytes, const struct iovd_frame *frame)
{
    return submit(d, picture, annex_b, bytes, frame, NULL);
}

static size_t prefix(const uint8_t *p, size_t n)
{
    if (n < 3 || p[0] || p[1])
        return 0;
    if (p[2] == 1)
        return 3;
    return n >= 4 && !p[2] && p[3] == 1 ? 4 : 0;
}

/* Normalize slices directly into the mapped upload buffer. */
static int prepare(iovd_decoder *d, const struct iovd_packet *packet, size_t *used)
{
    const uint8_t *p = packet->data;
    uint8_t *dst = d ? d->maps[0] : NULL;
    size_t left = packet->bytes, cap = d ? d->session.upload_bytes : UINT32_MAX;
    unsigned field = packet->nal_length_size, kind = 0;
    if (!p || !left || (field && field != 1 && field != 2 && field != 4))
        return IOVD_INVALID;
    while (left) {
        size_t n = 0;
        if (field) {
            if (left < field)
                return IOVD_INVALID;
            for (unsigned i = 0; i < field; ++i)
                n = (n << 8) | *p++;
            left -= field;
        } else {
            size_t start = prefix(p, left);
            if (!start)
                return IOVD_INVALID;
            p += start;
            left -= start;
            while (n < left) {
                const uint8_t *z = memchr(p + n, 0, left - n);
                n = z ? (size_t)(z - p) : left;
                if (!z || prefix(z, left - n))
                    break;
                ++n;
            }
        }
        if (!n || n > left || (*p & 0x80))
            return IOVD_INVALID;
        unsigned type = *p & 31;
        if (type == 1 || type == 5) {
            if ((kind && kind != type) || cap - *used < 4 || n > cap - *used - 4)
                return IOVD_INVALID;
            kind = type;
            if (dst) {
                memcpy(dst + *used, "\0\0\0\1", 4);
                memcpy(dst + *used + 4, p, n);
            }
            *used += 4 + n;
        } else if (type < 6 || type > 12) {
            return IOVD_UNSUPPORTED;
        }
        p += n;
        left -= n;
    }
    if (!d && kind == 1)
        return IOVD_NEED_IDR;
    return kind ? IOVD_OK : IOVD_INVALID;
}

int iovd_decode_into(iovd_decoder *d, const struct iovd_packet *packet,
                     const struct iovd_frame *frame)
{
    size_t bytes = 0;
    if (!d || !d->port || d->gpu || !packet || !packet->picture || !frame)
        return IOVD_INVALID;
    int rc = prepare(d, packet, &bytes);
    return rc ? rc : submit(d, packet->picture, d->maps[0], bytes, frame, NULL);
}

int iovd_decode(iovd_decoder *d, const struct iovd_packet *packet, iovd_surface **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!d || !d->port || d->closing || !packet || !packet->picture)
        return IOVD_INVALID;
    if (d->held)
        return IOVD_IN_USE;
    size_t bytes = 0;
    int rc = prepare(d, packet, &bytes);
    if (rc)
        return rc;
    uint32_t w = d->session.coded_width, h = d->session.coded_height;
    iovd_surface *f = calloc(1, sizeof(*f));
    if (!f)
        return IOVD_NO_MEMORY;
    f->refs = 1;
    f->info = (struct iovd_surface_info){iovd_storage_mode(d), w, h, packet->pts};
    struct iovd_frame frame = {0};
    if (!d->gpu) {
        /* valid_session checked that both planes fit in output_bytes. */
        size_t size = (size_t)w * h + (size_t)w * (h / 2);
        f->pixels = malloc(size);
        rc = f->pixels ? iovd_frame_init(&frame, IOVD_PIX_NV12, w, h, f->pixels, size)
                       : IOVD_NO_MEMORY;
    }
    if (!rc)
        rc = submit(d, packet->picture, d->maps[0], bytes, &frame, f);
    if (rc)
        iovd_surface_release(f);
    else
        *out = f;
    return rc;
}

const struct iovd_surface_info *iovd_surface_info_get(const iovd_surface *f)
{
    return f ? &f->info : NULL;
}

const uint8_t *iovd_surface_nv12(const iovd_surface *f) { return f ? f->pixels : NULL; }

iovd_surface *iovd_surface_retain(iovd_surface *f)
{
    if (!f || f->refs == UINT32_MAX)
        return NULL;
    ++f->refs;
    return f;
}

int iovd_surface_to_gl(iovd_surface *f, uint32_t y, uint32_t uv, uint32_t timeout)
{
    if (!f || !y || !uv || y == uv || !timeout || timeout > 2000)
        return IOVD_INVALID;
    if (!f->owner)
        return IOVD_UNSUPPORTED;
    if (f->imported)
        return IOVD_IN_USE;
    struct gpu_pack req = {1, sizeof(req), 0, f->owner->port};
    memcpy(req.token, f->token, sizeof(req.token));
    req.width = f->info.width;
    req.height = f->info.height;
    req.y = y;
    req.uv = uv;
    req.timeout = timeout;
    int result = gpu_pack_current(&req);
    if (result == PACK_NO_CONTEXT)
        return IOVD_UNSUPPORTED;
    f->imported = 1;
    if (result == PACK_OK)
        return IOVD_OK;
    if (result == PACK_UNSUPPORTED)
        return IOVD_UNSUPPORTED;
    f->pending = result != PACK_FAILED;
    return f->pending ? IOVD_GPU_PENDING : IOVD_IO_ERROR;
}

int iovd_surface_release(iovd_surface *f)
{
    if (!f || --f->refs)
        return IOVD_OK;
    iovd_decoder *d = f->owner;
    int rc = IOVD_OK;
    if (d) {
        struct gpu_retire req = {1, sizeof(req)};
        memcpy(req.token, f->token, sizeof(req.token));
        req.role = RDN_PRODUCER;
        req.pending = f->pending;
        d->held = 0;
        d->quarantined = f->pending;
        if (transport_call(d->port, RDN_GPU_RETIRE, &req, sizeof(req), NULL, 0) || f->pending) {
            disconnect(d);
            rc = IOVD_IO_ERROR;
        }
        if (d->closing)
            iovd_close(d);
    }
    if (f->released)
        f->released(f->context);
    free(f->pixels);
    free(f);
    return rc;
}

int stream_held(const iovd_stream *s)
{
    return s && s->decoder && s->decoder->held;
}

void surface_notify(iovd_surface *f, void (*released)(void *), void *context)
{
    f->released = released;
    f->context = context;
}

static int valid_metadata(const struct iovd_metadata *m, uint32_t w, uint32_t h)
{
    return !((m->left | m->right | m->top | m->bottom) & 1) &&
           m->left < w && m->right < w - m->left && m->top < h && m->bottom < h - m->top &&
           m->color.range <= IOVD_RANGE_FULL;
}

#ifdef IOVD_SOFTWARE
int surface_create(uint32_t w, uint32_t h, int64_t pts, const struct iovd_metadata *m,
                   iovd_surface **out, uint8_t **pixels)
{
    if (!w || !h || w > 8192 || h > 8192 || ((w | h) & 1) || !valid_metadata(m, w, h))
        return IOVD_UNSUPPORTED;
    iovd_surface *f = calloc(1, sizeof(*f));
    if (!f)
        return IOVD_NO_MEMORY;
    f->pixels = malloc((size_t)w * h * 3 / 2);
    if (!f->pixels) {
        free(f);
        return IOVD_NO_MEMORY;
    }
    f->info = (struct iovd_surface_info){IOVD_CPU, w, h, pts};
    f->refs = 1;
    f->metadata = *m;
    *pixels = f->pixels;
    *out = f;
    return IOVD_OK;
}
#endif

int iovd_surface_view(const iovd_surface *f, struct iovd_view *v)
{
    if (!f || !v)
        return IOVD_INVALID;
    const struct iovd_metadata *m = &f->metadata;
    uint32_t w = f->info.width, h = f->info.height;
    memset(v, 0, sizeof(*v));
    v->width = w - m->left - m->right;
    v->height = h - m->top - m->bottom;
    v->color = m->color;
    v->texcoords[0] = (float)m->left / w;
    v->texcoords[1] = (float)m->top / h;
    v->texcoords[2] = (float)(w - m->right) / w;
    v->texcoords[3] = (float)(h - m->bottom) / h;
    if (f->pixels) {
        v->stride = w;
        v->y = f->pixels + (size_t)m->top * w + m->left;
        v->uv = f->pixels + (size_t)w * h + (size_t)(m->top / 2) * w + m->left;
    }
    return IOVD_OK;
}

int iovd_surface_copy(const iovd_surface *f, const struct iovd_frame *frame)
{
    struct iovd_view v;
    struct iovd_session layout = {0};
    if (iovd_surface_view(f, &v) || !valid_frame(frame, v.width, v.height))
        return IOVD_INVALID;
    if (!v.y)
        return IOVD_UNSUPPORTED;
    layout.coded_width = v.width;
    layout.coded_height = v.height;
    layout.y_stride = layout.uv_stride = v.stride;
    layout.y_offset = v.y - f->pixels;
    layout.uv_offset = v.uv - f->pixels;
    copy_frame(frame, &layout, f->pixels);
    return IOVD_OK;
}

int iovd_color_transform(const struct iovd_color *c, float rows[3][4])
{
    float kr, kb;
    if (!c || !rows || c->range > IOVD_RANGE_FULL)
        return IOVD_INVALID;
    if (!c->range)
        return IOVD_UNSUPPORTED;
    switch (c->matrix) {
    case IOVD_BT470BG:
    case IOVD_SMPTE170M:
        kr = 0.299f;
        kb = 0.114f;
        break;
    case IOVD_BT709:
        kr = 0.2126f;
        kb = 0.0722f;
        break;
    case IOVD_BT2020_NCL:
        kr = 0.2627f;
        kb = 0.0593f;
        break;
    default:
        return IOVD_UNSUPPORTED;
    }
    float kg = 1 - kr - kb;
    int limited = c->range == IOVD_RANGE_LIMITED;
    float y = limited ? 255.f / 219 : 1, uv = limited ? 255.f / 224 : 1;
    float red = 2 * (1 - kr) * uv, blue = 2 * (1 - kb) * uv;
    float m[3][4] = {{y, 0, red}, {y, -kb * blue / kg, -kr * red / kg}, {y, blue, 0}};
    for (unsigned i = 0; i < 3; ++i)
        m[i][3] = -(limited ? 16.f / 219 : 0) - (128.f / 255) * (m[i][1] + m[i][2]);
    memcpy(rows, m, sizeof(m));
    return IOVD_OK;
}

int iovd_stream_create(uint32_t storage, iovd_stream **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (storage > IOVD_GPU)
        return IOVD_INVALID;
    iovd_stream *s = calloc(1, sizeof(*s));
    if (!s)
        return IOVD_NO_MEMORY;
    s->storage = storage;
    s->prefer_gpu = storage == IOVD_AUTO && iovd_gl_available();
    *out = s;
    return IOVD_OK;
}

const struct iovd_device *iovd_stream_device(const iovd_stream *s)
{
    return s ? iovd_get_device(s->decoder) : NULL;
}

static int select_decoder(iovd_stream *s, const struct iovd_h264_config *c,
                          const struct iovd_packet *p, int direct)
{
    if (!s || !valid_config(c) || !p || !p->picture || (direct && s->storage == IOVD_GPU))
        return IOVD_INVALID;
    iovd_decoder *d = s->decoder;
    if (d && d->held)
        return IOVD_IN_USE;
    if (d && d->quarantined)
        return IOVD_GPU_PENDING;
    if (d && d->port && !memcmp(c, &s->config, sizeof(*c)) && !(direct && d->gpu))
        return IOVD_OK;
    size_t used = 0;
    int rc = prepare(NULL, p, &used);
    if (rc || p->picture->reference_count)
        return rc ? rc : IOVD_NEED_IDR;
    iovd_close(d);
    s->decoder = NULL;
    rc = open_selected(c, s->storage, !direct && s->prefer_gpu, &s->decoder);
    if (!rc)
        s->config = *c;
    return rc;
}

int iovd_stream_decode(iovd_stream *s, const struct iovd_sample *sample, iovd_surface **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!sample || !valid_metadata(&sample->metadata, sample->config.coded_width,
                                    sample->config.coded_height))
        return IOVD_INVALID;
    int rc = select_decoder(s, &sample->config, &sample->packet, 0);
    if (!rc)
        rc = iovd_decode(s->decoder, &sample->packet, out);
    if (!rc)
        (*out)->metadata = sample->metadata;
    return rc;
}

int iovd_stream_decode_into(iovd_stream *s, const struct iovd_h264_config *c,
                            const struct iovd_packet *packet, const struct iovd_frame *frame)
{
    if (!c || !valid_config(c) || !valid_frame(frame, c->coded_width, c->coded_height))
        return IOVD_INVALID;
    int rc = select_decoder(s, c, packet, 1);
    return rc ? rc : iovd_decode_into(s->decoder, packet, frame);
}

void iovd_stream_close(iovd_stream *s)
{
    if (s)
        iovd_close(s->decoder);
    free(s);
}
