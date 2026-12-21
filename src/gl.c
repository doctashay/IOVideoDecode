#include <IOVideoDecode/IOVideoDecode.h>
#include "gpu.h"
#ifdef __APPLE__
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <string.h>
#endif

/* GLD symbols are local to the loaded driver bundle. Never load a second copy. */
int gpu_pack_current(const struct gpu_pack *request)
{
#ifdef __APPLE__
    for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
        const char *path = _dyld_get_image_name(i);
        if (!path || !strstr(path, "/RadeonNIGLDriver"))
            continue;
        void *driver = dlopen(path, RTLD_LAZY | RTLD_NOLOAD);
        if (!driver)
            continue;
        int (*query)(uint32_t, uint32_t *) = dlsym(driver, "RDNGLQueryVideoPackingV1");
        int (*pack)(const struct gpu_pack *) = dlsym(driver, "RDNGLPackVideoFrameV1");
        uint32_t caps = 0;
        if (query && pack && !query(1, &caps) && (caps & 1)) {
            int result = request ? pack(request) : PACK_OK;
            dlclose(driver);
            return result < 0 ? PACK_PENDING : result;
        }
        dlclose(driver);
    }
#else
    (void)request;
#endif
    return PACK_NO_CONTEXT;
}
