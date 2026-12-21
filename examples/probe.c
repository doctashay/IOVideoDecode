#include <IOVideoDecode/IOVideoDecode.h>
#include <stdio.h>

static void show(const struct iovd_device *device, void *context)
{
    const struct iovd_caps *c = &device->caps;
    const char *api = device->client_type == IOVD_CLIENT_TYPE ? "iovd" : "rdnv";
    (void)context;
    printf("%s (%s) ", device->name, api);
    if (!(c->flags & IOVD_READY)) {
        puts(c->flags == IOVD_RETRY ? "retry later" : "unavailable");
        return;
    }
    printf("H.264 -> NV12, up to %ux%u,%s%s%s, %s\n", c->max_width, c->max_height,
           c->profile_mask & IOVD_PROFILE_BASELINE ? " Baseline" : "",
           c->profile_mask & IOVD_PROFILE_MAIN ? " Main" : "",
           c->profile_mask & IOVD_PROFILE_HIGH ? " High" : "",
           c->flags & IOVD_BUSY ? "busy" : "ready");
}

int main(void)
{
    int rc = iovd_enumerate(show, NULL);
    if (rc)
        fprintf(stderr, "%s\n", iovd_strerror(rc));
    return rc != IOVD_OK;
}
