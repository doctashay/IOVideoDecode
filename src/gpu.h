#ifndef IOVD_GPU_H
#define IOVD_GPU_H
#include <stdint.h>

/* RadeonNI rdnv v1 and GLD packing v1. Never used on native iovd ports. */
enum { RDN_GPU_CAP = 16, RDN_GPU_CREATE = 2, RDN_GPU_DECODE = 5, RDN_GPU_RETIRE = 7,
       RDN_FIELD_NV12 = 1, RDN_PRODUCER = 1 };
struct gpu_output {
    uint32_t version, bytes, token[8], sequence, width, height, layout, reserved[2];
};
struct gpu_retire {
    uint32_t version, bytes, token[8], role, pending, reserved[4];
};
struct gpu_pack {
    uint32_t version, bytes, flags, connection, token[8], width, height, y, uv, timeout, reserved[7];
};
enum { PACK_NO_CONTEXT = -1, PACK_OK, PACK_UNSUPPORTED, PACK_FAILED, PACK_PENDING };
int gpu_pack_current(const struct gpu_pack *request);
#endif
