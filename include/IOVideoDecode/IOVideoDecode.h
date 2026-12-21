#ifndef IOVD_CLIENT_H
#define IOVD_CLIENT_H

#include <stddef.h>
#include "IOVideoDecodeABI.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IOVD_LIBRARY_VERSION "1.0.0"
#define IOVD_API_VERSION 1u

/* Compare the linked library with these headers before starting a session. */
const char *iovd_library_version(void);
uint32_t iovd_api_version(void);

typedef struct iovd_decoder iovd_decoder;

enum iovd_status {
    IOVD_OK = 0,
    IOVD_INVALID = -1,
    IOVD_UNSUPPORTED = -2,
    IOVD_IN_USE = -3,
    IOVD_IO_ERROR = -4,
    IOVD_BAD_REPLY = -5,
    IOVD_NO_MEMORY = -6
};

struct iovd_device {
    char name[128];
    uint32_t client_type;
    struct iovd_caps caps;
};

/* The device pointer is valid for the callback only. */
typedef void (*iovd_device_callback)(const struct iovd_device *device, void *context);
int iovd_enumerate(iovd_device_callback callback, void *context);
int iovd_supports_h264(const struct iovd_caps *caps, const struct iovd_h264_config *config);

/* Start a new decoder for each configuration. Serialize calls per decoder. */
int iovd_open_h264(const struct iovd_h264_config *config, iovd_decoder **decoder);
const struct iovd_device *iovd_get_device(const iovd_decoder *decoder);

/* One access unit in decode order. Output is tightly packed NV12 at coded size. */
int iovd_decode_h264(iovd_decoder *decoder, const struct iovd_h264_picture *picture,
                     const void *annex_b, size_t bytes, void *nv12, size_t capacity);
void iovd_close(iovd_decoder *decoder);
const char *iovd_strerror(int status);

#ifdef __cplusplus
}
#endif
#endif
