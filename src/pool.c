#include <IOVideoDecode/IOVideoDecode.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <dlfcn.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

struct pair {
    GLuint names[2];
    uint32_t width, height;
    uint64_t lease;
    int drawn;
};

struct iovd_gl_pool {
    CGLContextObj context;
    unsigned capacity;
    uint64_t serial;
    int pending;
    CGLContextObj (*current)(void);
    void (*get)(GLenum, GLint *);
    void (*gen)(GLsizei, GLuint *);
    void (*bind)(GLenum, GLuint);
    void (*param)(GLenum, GLenum, GLint);
    void (*image)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*remove)(GLsizei, const GLuint *);
    void (*finish)(void);
    GLenum (*error)(void);
    struct pair slots[];
};

int iovd_gl_pool_create(unsigned capacity, iovd_gl_pool **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!capacity || capacity > 32)
        return IOVD_INVALID;
    if (!iovd_gl_available())
        return IOVD_UNSUPPORTED;
    iovd_gl_pool *p = calloc(1, sizeof(*p) + capacity * sizeof(struct pair));
    if (!p)
        return IOVD_NO_MEMORY;
    p->capacity = capacity;
    p->current = dlsym(RTLD_DEFAULT, "CGLGetCurrentContext");
    p->get = dlsym(RTLD_DEFAULT, "glGetIntegerv");
    p->gen = dlsym(RTLD_DEFAULT, "glGenTextures");
    p->bind = dlsym(RTLD_DEFAULT, "glBindTexture");
    p->param = dlsym(RTLD_DEFAULT, "glTexParameteri");
    p->image = dlsym(RTLD_DEFAULT, "glTexImage2D");
    p->remove = dlsym(RTLD_DEFAULT, "glDeleteTextures");
    p->finish = dlsym(RTLD_DEFAULT, "glFinish");
    p->error = dlsym(RTLD_DEFAULT, "glGetError");
    if (!p->current || !p->get || !p->gen || !p->bind || !p->param || !p->image ||
        !p->remove || !p->finish || !p->error || !(p->context = p->current())) {
        free(p);
        return IOVD_UNSUPPORTED;
    }
    *out = p;
    return IOVD_OK;
}

static int allocate_pair(iovd_gl_pool *p, struct pair *slot, uint32_t w, uint32_t h)
{
    GLint previous = 0, unpack = 0;
    p->get(GL_TEXTURE_BINDING_2D, &previous);
    p->get(0x88ef, &unpack); /* GL_PIXEL_UNPACK_BUFFER_BINDING */
    if (unpack || p->error())
        return IOVD_INVALID;
    GLuint names[2] = {0};
    p->gen(2, names);
    for (unsigned i = 0; i < 2 && names[i]; ++i) {
        p->bind(GL_TEXTURE_2D, names[i]);
        p->param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        p->param(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p->param(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p->param(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        /* R8 and RG8 predate their SDK declarations on these systems. */
        p->image(GL_TEXTURE_2D, 0, i ? 0x822b : 0x8229, w >> i, h >> i, 0,
                 i ? 0x8227 : GL_RED, GL_UNSIGNED_BYTE, NULL);
    }
    p->bind(GL_TEXTURE_2D, previous);
    if (p->error() || !names[0] || !names[1]) {
        p->remove(2, names);
        return IOVD_IO_ERROR;
    }
    p->remove(2, slot->names);
    memcpy(slot->names, names, sizeof(names));
    slot->width = w;
    slot->height = h;
    return IOVD_OK;
}

int iovd_gl_pool_import(iovd_gl_pool *p, iovd_surface *f, uint32_t timeout,
                        struct iovd_textures *out)
{
    if (!p || !f || !out || !timeout || timeout > 2000 || p->serial == UINT64_MAX)
        return IOVD_INVALID;
    if (p->pending)
        return IOVD_GPU_PENDING;
    const struct iovd_surface_info *info = iovd_surface_info_get(f);
    if (info->storage != IOVD_GPU || p->current() != p->context)
        return IOVD_UNSUPPORTED;
    struct pair *slot = NULL;
    for (unsigned i = 0; i < p->capacity; ++i) {
        struct pair *candidate = &p->slots[i];
        if (candidate->lease)
            continue;
        if (!slot || !candidate->names[0])
            slot = candidate;
        if (candidate->width == info->width && candidate->height == info->height) {
            slot = candidate;
            break;
        }
    }
    if (!slot)
        return IOVD_AGAIN;
    if (slot->drawn) {
        /* The packer writes from a separate Gallium context. */
        p->finish();
        for (unsigned i = 0; i < p->capacity; ++i)
            if (!p->slots[i].lease)
                p->slots[i].drawn = 0;
    }
    if (slot->width != info->width || slot->height != info->height) {
        int rc = allocate_pair(p, slot, info->width, info->height);
        if (rc)
            return rc;
    }
    int rc = iovd_surface_to_gl(f, slot->names[0], slot->names[1], timeout);
    if (rc) {
        p->pending = rc == IOVD_GPU_PENDING;
        return rc;
    }
    slot->lease = ++p->serial;
    *out = (struct iovd_textures){slot->names[0], slot->names[1], slot->width, slot->height,
                                  slot->lease};
    return iovd_surface_view(f, &out->view);
}

int iovd_gl_pool_release(iovd_gl_pool *p, const struct iovd_textures *t)
{
    if (!p || !t || !t->serial || p->current() != p->context)
        return IOVD_INVALID;
    for (unsigned i = 0; i < p->capacity; ++i) {
        struct pair *s = &p->slots[i];
        if (s->lease == t->serial && s->names[0] == t->y && s->names[1] == t->uv) {
            s->lease = 0;
            s->drawn = 1;
            return IOVD_OK;
        }
    }
    return IOVD_INVALID;
}

int iovd_gl_pool_close(iovd_gl_pool *p)
{
    if (!p)
        return IOVD_OK;
    if (p->pending) {
        free(p);
        return IOVD_GPU_PENDING;
    }
    if (p->current() != p->context)
        return IOVD_INVALID;
    for (unsigned i = 0; i < p->capacity; ++i)
        if (p->slots[i].lease)
            return IOVD_IN_USE;
    for (unsigned i = 0; i < p->capacity; ++i)
        p->remove(2, p->slots[i].names);
    free(p);
    return IOVD_OK;
}
#endif
