#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#ifdef __APPLE__
#define _XOPEN_SOURCE
#endif

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "szqueue.h"
#include "coronapriv.h"

#if defined(_WIN32) && !defined(ENOBUFS)
#include <winsock.h>
#define ENOBUFS WSAENOBUFS
#endif

// Returns 0 if the queue is not at capacity. Returns 1 otherwise.
static inline int szqueue_at_capacity(szqueue_t* queue)
{
    return queue->size >= queue->capacity;
}

static void szqueue_finalizer(void* q) {
    linfo("szqueue dtor %p\n", q);
}

// Allocates and returns a new queue. The capacity specifies the maximum
// number of items that can be in the queue at one time. A capacity greater
// than INT_MAX / sizeof(void*) is considered an error. Returns NULL if
// initialization failed.
szqueue_t* szqueue_init(size_t capacity)
{
    if (capacity > INT_MAX / sizeof(void*))
    {
        errno = EINVAL;
        return NULL;
    }

    szqueue_t* queue = (szqueue_t*) crn_gc_malloc(sizeof(szqueue_t));
    void**   data  = (void**) crn_gc_malloc(capacity * sizeof(void*));
    if (!queue || !data)
    {
        // In case of free(NULL), no operation is performed.
        crn_gc_free(queue);
        crn_gc_free(data);
        errno = ENOMEM;
        return NULL;
    }
    crn_set_finalizer(queue, szqueue_finalizer);

    queue->size = 0;
    queue->next = 0;
    queue->capacity = capacity;
    queue->data = data;
    return queue;
}

// Releases the queue resources.
void szqueue_dispose(szqueue_t* queue)
{
    crn_set_finalizer(queue, nilptr);
    crn_gc_free(queue->data);
    crn_gc_free(queue);
}

// Enqueues an item in the queue. Returns 0 is the add succeeded or -1 if it
// failed. If -1 is returned, errno will be set.
int szqueue_add(szqueue_t* queue, void* value)
{
    if (szqueue_at_capacity(queue))
    {
        errno = ENOBUFS;
        return -1;
    }

    int pos = queue->next + queue->size;
    if (pos >= queue->capacity)
    {
       pos -= queue->capacity;
    }

    queue->data[pos] = value;

    queue->size++;
    return 0;
}

// Dequeues an item from the head of the queue. Returns NULL if the queue is
// empty.
void* szqueue_remove(szqueue_t* queue)
{
    void* value = NULL;

    if (queue->size > 0)
    {
        value = queue->data[queue->next];
        queue->data[queue->next] = 0;
        queue->next++;
        queue->size--;
        if (queue->next >= queue->capacity)
        {
            queue->next -= queue->capacity;
        }
    }

    return value;
}

// Removes the first occurrence of a specific item (by pointer identity),
// preserving the order of the remaining items. Returns 0 if the item was
// removed, -1 if it was not found.
int szqueue_remove_value(szqueue_t* queue, void* value)
{
    // Size is bounded by capacity (see szqueue_add), so a linear scan is fine.
    for (int k = 0; k < queue->size; k++)
    {
        int pos = queue->next + k;
        if (pos >= queue->capacity)
        {
            pos -= queue->capacity;
        }
        if (queue->data[pos] != value)
        {
            continue;
        }

        // Shift the following items one slot toward the front.
        for (int j = k; j + 1 < queue->size; j++)
        {
            int cur = queue->next + j;
            int nxt = cur + 1;
            if (cur >= queue->capacity)
            {
                cur -= queue->capacity;
            }
            if (nxt >= queue->capacity)
            {
                nxt -= queue->capacity;
            }
            queue->data[cur] = queue->data[nxt];
        }

        int last = queue->next + queue->size - 1;
        if (last >= queue->capacity)
        {
            last -= queue->capacity;
        }
        queue->data[last] = NULL;
        queue->size--;
        return 0;
    }

    return -1;
}

// Returns, but does not remove, the head of the queue. Returns NULL if the
// queue is empty.
void* szqueue_peek(szqueue_t* queue)
{
    return queue->size ? queue->data[queue->next] : NULL;
}
