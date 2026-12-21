#include "stream.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct job {
    struct iovd_sample sample;
    struct iovd_h264_picture picture;
    void *data;
    iovd_surface *result;
    int status;
};

struct iovd_async {
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    iovd_stream *stream;
    unsigned depth, head, count, ready;
    int stop, gpu_wait, borrowed;
    struct job jobs[];
};

static void returned(void *context)
{
    iovd_async *q = context;
    pthread_mutex_lock(&q->lock);
    q->gpu_wait = q->borrowed = 0;
    pthread_cond_broadcast(&q->changed);
    pthread_mutex_unlock(&q->lock);
}

static void *worker(void *context)
{
    iovd_async *q = context;
    pthread_mutex_lock(&q->lock);
    while (!q->stop) {
        if (q->gpu_wait || q->ready == q->count) {
            pthread_cond_wait(&q->changed, &q->lock);
            continue;
        }
        struct job *j = &q->jobs[(q->head + q->ready) % q->depth];
        pthread_mutex_unlock(&q->lock);
        j->status = iovd_stream_decode(q->stream, &j->sample, &j->result);
        free(j->data);
        j->data = NULL;
        if (j->status && j->status != IOVD_GPU_PENDING) {
            /* A failed queued picture cannot be retried ahead of its dependents. */
            iovd_close(q->stream->decoder);
            q->stream->decoder = NULL;
        }
        pthread_mutex_lock(&q->lock);
        q->gpu_wait = j->result && iovd_surface_info_get(j->result)->storage == IOVD_GPU;
        ++q->ready;
        pthread_cond_broadcast(&q->changed);
    }
    pthread_mutex_unlock(&q->lock);
    return NULL;
}

int iovd_async_create(uint32_t storage, unsigned depth, iovd_async **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!depth || depth > 16)
        return IOVD_INVALID;
    iovd_async *q = calloc(1, sizeof(*q) + depth * sizeof(struct job));
    if (!q)
        return IOVD_NO_MEMORY;
    q->depth = depth;
    int rc = iovd_stream_create(storage, &q->stream);
    if (rc)
        goto fail;
    rc = IOVD_IO_ERROR;
    if (pthread_mutex_init(&q->lock, NULL))
        goto fail;
    if (pthread_cond_init(&q->changed, NULL))
        goto mutex;
    if (pthread_create(&q->thread, NULL, worker, q)) {
        pthread_cond_destroy(&q->changed);
        goto mutex;
    }
    *out = q;
    return IOVD_OK;
mutex:
    pthread_mutex_destroy(&q->lock);
fail:
    iovd_stream_close(q->stream);
    free(q);
    return rc;
}

int iovd_submit(iovd_async *q, const struct iovd_sample *s)
{
    if (!q || !s || !s->packet.picture || !s->packet.data || !s->packet.bytes ||
        s->packet.bytes > 16u * 1024 * 1024)
        return IOVD_INVALID;
    pthread_mutex_lock(&q->lock);
    if (q->count == q->depth) {
        pthread_mutex_unlock(&q->lock);
        return IOVD_AGAIN;
    }
    struct job *j = &q->jobs[(q->head + q->count) % q->depth];
    j->data = malloc(s->packet.bytes);
    if (!j->data) {
        pthread_mutex_unlock(&q->lock);
        return IOVD_NO_MEMORY;
    }
    memcpy(j->data, s->packet.data, s->packet.bytes);
    j->picture = *s->packet.picture;
    j->sample = *s;
    j->sample.packet.data = j->data;
    j->sample.packet.picture = &j->picture;
    ++q->count;
    pthread_cond_broadcast(&q->changed);
    pthread_mutex_unlock(&q->lock);
    return IOVD_OK;
}

int iovd_receive(iovd_async *q, int wait, iovd_surface **out)
{
    if (!out)
        return IOVD_INVALID;
    *out = NULL;
    if (!q)
        return IOVD_INVALID;
    pthread_mutex_lock(&q->lock);
    while (!q->ready) {
        if (!wait || !q->count || q->borrowed) {
            int rc = q->borrowed ? IOVD_IN_USE : IOVD_AGAIN;
            pthread_mutex_unlock(&q->lock);
            return rc;
        }
        pthread_cond_wait(&q->changed, &q->lock);
    }
    struct job *j = &q->jobs[q->head];
    *out = j->result;
    j->result = NULL;
    int status = j->status;
    if (*out && iovd_surface_info_get(*out)->storage == IOVD_GPU) {
        q->borrowed = 1;
        surface_notify(*out, returned, q);
    }
    q->head = (q->head + 1) % q->depth;
    --q->ready;
    --q->count;
    pthread_mutex_unlock(&q->lock);
    return status;
}

int iovd_async_close(iovd_async *q)
{
    if (!q)
        return IOVD_OK;
    pthread_mutex_lock(&q->lock);
    if (q->borrowed) {
        pthread_mutex_unlock(&q->lock);
        return IOVD_IN_USE;
    }
    q->stop = 1;
    pthread_cond_broadcast(&q->changed);
    pthread_mutex_unlock(&q->lock);
    pthread_join(q->thread, NULL);
    int rc = IOVD_OK;
    for (unsigned i = 0; i < q->depth; ++i) {
        free(q->jobs[i].data);
        if (iovd_surface_release(q->jobs[i].result))
            rc = IOVD_IO_ERROR;
    }
    iovd_stream_close(q->stream);
    pthread_cond_destroy(&q->changed);
    pthread_mutex_destroy(&q->lock);
    free(q);
    return rc;
}
