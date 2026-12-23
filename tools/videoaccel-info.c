#include <libvideoaccel/videoaccel.h>
#include <stdio.h>
#include <string.h>
#include "red_frame.h"

static void version(void)
{
    printf("libvideoaccel %s (C API v%u)\n", iovd_library_version(), iovd_api_version());
}

static void show(const struct iovd_device *dev, void *context)
{
    static const unsigned levels[] = {10, 11, 12, 13, 20, 21, 22, 30, 31, 32, 40, 41, 42, 50, 51};
    const struct iovd_caps *c = &dev->caps;
    int *ready = context;
    const char *state = "unavailable";
    if (c->flags == IOVD_RETRY)
        state = "retry later";
    else if (c->flags & IOVD_BUSY)
        state = "busy";
    else if (c->flags == IOVD_READY) {
        state = "ready";
        *ready = 1;
    }

    printf("\nDriver:             %s\n", dev->name);
    printf("Interface:          %s v%u\n", dev->client_type == IOVD_CLIENT_TYPE ? "iovd" : "rdnv",
           c->version);
    printf("Status:             %s\n", state);
    if (!(c->flags & IOVD_READY))
        return;

    printf("H.264 profiles:    %s%s%s\n",
           c->profile_mask & IOVD_PROFILE_BASELINE ? " Baseline" : "",
           c->profile_mask & IOVD_PROFILE_MAIN ? " Main" : "",
           c->profile_mask & IOVD_PROFILE_HIGH ? " High" : "");
    printf("H.264 levels:      ");
    for (unsigned i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i)
        if (c->level_mask & (1u << i))
            printf(" %u.%u", levels[i] / 10, levels[i] % 10);
    printf("\nMaximum coded size: %ux%u\n", c->max_width, c->max_height);
    printf("Reference frames:   %u\n", c->max_refs);
    printf("Maximum upload:     %u bytes\n", c->max_upload_bytes);
    printf("Maximum sessions:   %u\n", c->max_sessions);
    printf("Output:             NV12 (%u slots)\n", c->output_slots);
    if (dev->client_type != IOVD_CLIENT_TYPE && (c->output_mask & IOVD_OUTPUT_RDN_GPU))
        puts("GPU surfaces:       RadeonNI field NV12 (one outstanding frame)");
    puts("Client layouts:     NV12 NV21 I420 YV12 Y8");
}

static void codecs(const char *label, uint32_t mask)
{
    printf("%-20s%s%s%s%s%s%s%s%s\n", label, mask ? "" : " none",
           mask & IOVD_CODEC_H264 ? " H.264" : "", mask & IOVD_CODEC_MPEG2 ? " MPEG-2" : "",
           mask & IOVD_CODEC_MPEG4 ? " MPEG-4-Part-2" : "", mask & IOVD_CODEC_VC1 ? " VC-1" : "",
           mask & IOVD_CODEC_HEVC ? " HEVC" : "", mask & IOVD_CODEC_HEVC10 ? " HEVC-Main10" : "",
           mask & IOVD_CODEC_JPEG ? " JPEG" : "");
}

static void available(const struct iovd_device *device, void *ctx)
{
    uint32_t *mask = ctx;
    if (device->caps.flags & IOVD_READY)
        *mask |= device->caps.codec_mask & IOVD_CODEC_H264;
}

static int report_codecs(void)
{
    uint32_t live = 0;
    int rc = iovd_enumerate(available, &live);
    if (rc && rc != IOVD_UNSUPPORTED)
        return rc;
    codecs("Driver interface", live);
    codecs("Software build", iovd_software_codecs());
    puts("Theoretical silicon capabilities only (not probed)");
    uint32_t base = IOVD_CODEC_H264 | IOVD_CODEC_MPEG2 | IOVD_CODEC_MPEG4 | IOVD_CODEC_VC1;
    codecs("UVD 3.1", base);
    codecs("UVD 6.0", base | IOVD_CODEC_HEVC | IOVD_CODEC_JPEG);
    codecs("UVD 6.2/6.3/7.0/7.2", base | IOVD_CODEC_HEVC | IOVD_CODEC_HEVC10 | IOVD_CODEC_JPEG);
    return 0;
}

int main(int argc, char **argv)
{
    const char *arg = argc == 2 ? argv[1] : "";
    if (argc > 1 && strcmp(arg, "--codecs") && strcmp(arg, "--version") && strcmp(arg, "--self-test")) {
        int help = !strcmp(arg, "--help") || !strcmp(arg, "-h");
        fputs("Usage: videoaccel-info [--version | --codecs | --self-test | --help]\n"
              "  No options   List accelerators and H.264 capabilities.\n"
              "  --codecs     Separate driver, software and theoretical codec support.\n"
              "  --self-test  Decode a Baseline frame and verify every NV12 byte.\n",
              help ? stdout : stderr);
        return help ? 0 : 2;
    }
    version();
    if (!strcmp(arg, "--version"))
        return 0;
    if (iovd_api_version() != IOVD_API_VERSION) {
        fprintf(stderr, "videoaccel-info requires C API v%u\n", IOVD_API_VERSION);
        return 1;
    }
    if (!strcmp(arg, "--codecs")) {
        int status = report_codecs();
        if (status)
            fprintf(stderr, "Codec query failed (%s)\n", iovd_strerror(status));
        return status != 0;
    }
    if (!strcmp(arg, "--self-test"))
        return check_red_frame();

    int ready = 0;
    int rc = iovd_enumerate(show, &ready);
    if (rc)
        fprintf(stderr, "libvideoaccel: %s\n", iovd_strerror(rc));
    return rc || !ready;
}
