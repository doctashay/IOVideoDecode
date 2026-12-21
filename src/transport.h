#ifndef IOVD_TRANSPORT_H
#define IOVD_TRANSPORT_H
#include <IOVideoDecode/IOVideoDecode.h>

#define IOVD_LEGACY_TYPE 0x72646e76u
typedef uint32_t iovd_handle;
typedef int (*iovd_visit)(iovd_handle service, const char *name, void *context);

int transport_list(iovd_visit visit, void *context);
int transport_open(iovd_handle service, uint32_t type, iovd_handle *connection);
void transport_close(iovd_handle connection);
int transport_call(iovd_handle connection, uint32_t selector, const void *in, size_t in_bytes,
                   void *out, size_t out_bytes);
int transport_map(iovd_handle connection, uint32_t type, int readonly, void **address,
                  size_t *length);
void transport_unmap(iovd_handle connection, uint32_t type, void *address);
void transport_wait(void);
#endif
