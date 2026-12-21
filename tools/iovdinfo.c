#include <IOVideoDecode/IOVideoDecode.h>
#include <stdio.h>
#include <string.h>
#include "red_frame.h"

static void version(void)
{
    printf("IOVideoDecode %s (C API v%u)\n", iovd_library_version(), iovd_api_version());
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
}

int main(int argc, char **argv)
{
    const char *arg = argc == 2 ? argv[1] : "";
    if (argc > 1 && strcmp(arg, "--version") && strcmp(arg, "--self-test")) {
        int help = !strcmp(arg, "--help") || !strcmp(arg, "-h");
        fputs("Usage: iovdinfo [--version | --self-test | --help]\n"
              "  No options   List accelerators and H.264 capabilities.\n"
              "  --self-test  Decode a Baseline frame and verify every NV12 byte.\n",
              help ? stdout : stderr);
        return help ? 0 : 2;
    }
    version();
    if (!strcmp(arg, "--version"))
        return 0;
    if (iovd_api_version() != IOVD_API_VERSION) {
        fprintf(stderr, "iovdinfo requires C API v%u\n", IOVD_API_VERSION);
        return 1;
    }
    if (!strcmp(arg, "--self-test"))
        return check_red_frame();

    int ready = 0;
    int rc = iovd_enumerate(show, &ready);
    if (rc)
        fprintf(stderr, "IOVideoDecode: %s\n", iovd_strerror(rc));
    return rc || !ready;
}
