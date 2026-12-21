#include "transport.h"
#include <AvailabilityMacros.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOAccelClientConnect.h>
#include <unistd.h>

#if defined(__LP64__) && __LP64__
typedef mach_vm_address_t map_address_t;
typedef mach_vm_size_t map_size_t;
#else
typedef vm_address_t map_address_t;
typedef vm_size_t map_size_t;
#endif

static int status(kern_return_t result)
{
    switch (result) {
    case KERN_SUCCESS:
        return IOVD_OK;
    case kIOReturnUnsupported:
        return IOVD_UNSUPPORTED;
    case kIOReturnBusy:
    case kIOReturnExclusiveAccess:
        return IOVD_IN_USE;
    case kIOReturnNoMemory:
        return IOVD_NO_MEMORY;
    default:
        return IOVD_IO_ERROR;
    }
}

int transport_list(iovd_visit visit, void *context)
{
    io_iterator_t it;
    io_service_t service;
    CFMutableDictionaryRef match = IOServiceMatching(kIOAcceleratorClassName);
    if (!match || IOServiceGetMatchingServices(kIOMasterPortDefault, match, &it))
        return IOVD_IO_ERROR;
    while ((service = IOIteratorNext(it))) {
        io_name_t name = {0};
        IOObjectGetClass(service, name);
        int stop = visit(service, name, context);
        IOObjectRelease(service);
        if (stop)
            break;
    }
    IOObjectRelease(it);
    return IOVD_OK;
}

int transport_open(iovd_handle service, uint32_t type, iovd_handle *connection)
{
    io_connect_t port = IO_OBJECT_NULL;
    int rc = status(IOServiceOpen(service, mach_task_self(), type, &port));
    if (!rc)
        *connection = port;
    return rc;
}

void transport_close(iovd_handle connection) { IOServiceClose(connection); }

int transport_call(iovd_handle connection, uint32_t selector, const void *in, size_t in_bytes,
                   void *out, size_t out_bytes)
{
    kern_return_t kr;
#if MAC_OS_X_VERSION_MIN_REQUIRED < 1050
    IOByteCount received = out_bytes;
    if (!in)
        kr = IOConnectMethodScalarIStructureO(connection, selector, 0, &received, out);
    else if (!out)
        kr = IOConnectMethodScalarIStructureI(connection, selector, 0, in_bytes, (void *)in);
    else
        kr = IOConnectMethodStructureIStructureO(connection, selector, in_bytes, &received,
                                                 (void *)in, out);
#else
    size_t received = out_bytes;
    kr = IOConnectCallStructMethod(connection, selector, in, in_bytes, out, &received);
#endif
    if (kr)
        return status(kr);
    return received == out_bytes ? IOVD_OK : IOVD_BAD_REPLY;
}

int transport_map(iovd_handle connection, uint32_t type, int readonly, void **address,
                  size_t *length)
{
    map_address_t base = 0;
    map_size_t size = 0;
    IOOptionBits flags = kIOMapAnywhere | (readonly ? kIOMapReadOnly : 0);
    int rc = status(IOConnectMapMemory(connection, type, mach_task_self(), &base, &size, flags));
    if (rc)
        return rc;
    *address = (void *)base;
    *length = size;
    return IOVD_OK;
}

void transport_unmap(iovd_handle connection, uint32_t type, void *address)
{
    IOConnectUnmapMemory(connection, type, mach_task_self(), (map_address_t)address);
}

void transport_wait(void) { usleep(1000); }
