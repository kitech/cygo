#include <assert.h>
#include <stddef.h>

#include "cxlfqueue.h"
#include "cxlfhash.h"
#include "cxatomic.h"
#include "coronagc.h"
#include "corona_util.h"

#if defined(_WIN32)

typedef struct cxlfqnode {
    struct cxlfqnode* next;
    void* data;
} cxlfqnode;

static void cxlfqueue_lock(cxlfqueue* q) {
    unsigned spins = 0;
    while (!cxatomic_casint(&q->lock, 0, 1)) {
        if (++spins < 64) { continue; }
        crn_fiber_yield(); // 持锁线程可能被抢占，别白烧时间片
        spins = 0;
    }
}

static void cxlfqueue_unlock(cxlfqueue* q) {
    cxatomic_setint(&q->lock, 0);
}

static void cxlfqueue_ulock(cxlfqueue* q) {
    unsigned spins = 0;
    while (!cxatomic_casint(&q->ulock, 0, 1)) {
        if (++spins < 64) { continue; }
        crn_fiber_yield();
        spins = 0;
    }
}

static void cxlfqueue_uunlock(cxlfqueue* q) {
    cxatomic_setint(&q->ulock, 0);
}

void cxlfqueue_init(cxlfqueue* q) {
    q->head = NULL;
    q->tail = NULL;
    q->lock = 0;
    q->ulock = 0;
    q->set = NULL;
    q->count = 0;
}

void cxlfqueue_init_unique(cxlfqueue* q) {
    cxlfqueue_init(q);
    q->set = cxlfhash_new(1024);
}

cxlfqueue* cxlfqueue_new(void) {
    cxlfqueue* q = (cxlfqueue*)crn_gc_malloc(sizeof(*q));
    assert(q != NULL);
    cxlfqueue_init(q);
    return q;
}

cxlfqueue* cxlfqueue_new_unique(void) {
    cxlfqueue* q = (cxlfqueue*)crn_gc_malloc(sizeof(*q));
    assert(q != NULL);
    cxlfqueue_init_unique(q);
    return q;
}

void cxlfqueue_destroy(cxlfqueue* q) {
    assert(q->head == NULL); // 销毁前必须为空
    q->head = NULL;
    q->tail = NULL;
    q->lock = 0;
    q->ulock = 0;
    q->set = NULL;
    q->count = 0;
}

void cxlfqueue_free(cxlfqueue* q) {
    if (q == NULL) { return; }
    q->head = NULL;
    q->tail = NULL;
    q->lock = 0;
    q->ulock = 0;
    q->set = NULL;
    q->count = 0;
    crn_gc_free(q);
}

static void cxlfqueue_enq(cxlfqueue* q, cxlfqnode* n) {
    q->count++;
    n->next = NULL;
    if (q->tail == NULL) {
        q->head = n;
        q->tail = n;
    } else {
        q->tail->next = n;
        q->tail = n;
    }
}

static cxlfqnode* cxlfqueue_deq(cxlfqueue* q) {
    cxlfqnode* n = q->head;
    if (n == NULL) { return NULL; }
    q->head = n->next;
    if (q->head == NULL) { q->tail = NULL; }
    n->next = NULL;
    q->count--;
    return n;
}

void cxlfqueue_push(cxlfqueue* q, void* data) {
    assert(data != NULL); // 队列用 NULL 表示空，不能入队 NULL
    assert(q->set == NULL); // 去重队列请用 push_unique
    cxlfqnode* n = (cxlfqnode*)crn_gc_malloc(sizeof(*n));
    assert(n != NULL);
    n->next = NULL;
    n->data = data;
    cxlfqueue_lock(q);
    cxlfqueue_enq(q, n);
    cxlfqueue_unlock(q);
}

bool cxlfqueue_push_unique(cxlfqueue* q, void* data) {
    assert(data != NULL); // 队列用 NULL 表示空，不能入队 NULL
    assert(q->set != NULL);
    cxlfqnode* n = (cxlfqnode*)crn_gc_malloc(sizeof(*n));
    assert(n != NULL);
    n->next = NULL;
    n->data = data;
    cxlfqueue_ulock(q);
    if (!cxlfhash_add_unique(q->set, (uint64_t)(uintptr_t)data, data)) {
        cxlfqueue_uunlock(q);
        return false;
    }
    cxlfqueue_lock(q);
    cxlfqueue_enq(q, n);
    cxlfqueue_unlock(q);
    cxlfqueue_uunlock(q);
    return true;
}

void* cxlfqueue_peek(cxlfqueue* q) {
    cxlfqueue_lock(q);
    void* data = (q->head != NULL) ? q->head->data : NULL;
    cxlfqueue_unlock(q);
    return data;
}

void* cxlfqueue_pop(cxlfqueue* q) {
    if (q->set != NULL) { cxlfqueue_ulock(q); } // 与 push_unique 成对原子
    cxlfqueue_lock(q);
    cxlfqnode* n = cxlfqueue_deq(q);
    cxlfqueue_unlock(q);
    if (n != NULL && q->set != NULL) {
        (void)cxlfhash_remove(q->set, (uint64_t)(uintptr_t)n->data);
    }
    if (q->set != NULL) { cxlfqueue_uunlock(q); }
    return n != NULL ? n->data : NULL;
}

void* cxlfqueue_pop_locked(cxlfqueue* q) {
    assert(q->set == NULL); // 去重队列只支持单消费者 pop
    return cxlfqueue_pop(q);
}

bool cxlfqueue_empty(cxlfqueue* q) {
    cxlfqueue_lock(q);
    bool e = q->head == NULL;
    cxlfqueue_unlock(q);
    return e;
}

uint64_t cxlfqueue_size(cxlfqueue* q) {
    cxlfqueue_lock(q);
    uint64_t n = q->count;
    cxlfqueue_unlock(q);
    return n;
}

#else /* POSIX: liburcu wfcqueue */

typedef struct cxlfqnode {
    struct cds_wfcq_node node;
    void* data;
} cxlfqnode;

static void cxlfqueue_ulock(cxlfqueue* q) {
    unsigned spins = 0;
    while (!cxatomic_casint(&q->ulock, 0, 1)) {
        if (++spins < 64) { continue; }
        crn_fiber_yield();
        spins = 0;
    }
}

static void cxlfqueue_uunlock(cxlfqueue* q) {
    cxatomic_setint(&q->ulock, 0);
}

void cxlfqueue_init(cxlfqueue* q) {
    cds_wfcq_init(&q->head, &q->tail);
    q->ulock = 0;
    q->set = NULL;
    q->count = 0;
}

void cxlfqueue_init_unique(cxlfqueue* q) {
    cxlfqueue_init(q);
    q->set = cxlfhash_new(1024);
}

cxlfqueue* cxlfqueue_new(void) {
    cxlfqueue* q = (cxlfqueue*)crn_gc_malloc(sizeof(*q));
    assert(q != NULL);
    cxlfqueue_init(q);
    return q;
}

cxlfqueue* cxlfqueue_new_unique(void) {
    cxlfqueue* q = (cxlfqueue*)crn_gc_malloc(sizeof(*q));
    assert(q != NULL);
    cxlfqueue_init_unique(q);
    return q;
}

void cxlfqueue_destroy(cxlfqueue* q) {
    assert(q->count == 0); // 销毁前必须为空
    cds_wfcq_destroy(&q->head, &q->tail);
}

void cxlfqueue_free(cxlfqueue* q) {
    if (q == NULL) { return; }
    cds_wfcq_destroy(&q->head, &q->tail);
    crn_gc_free(q);
}

void cxlfqueue_push(cxlfqueue* q, void* data) {
    assert(data != NULL); // 队列用 NULL 表示空，不能入队 NULL
    assert(q->set == NULL); // 去重队列请用 push_unique
    cxlfqnode* n = (cxlfqnode*)crn_gc_malloc(sizeof(*n));
    assert(n != NULL);
    n->data = data;
    cds_wfcq_node_init(&n->node);
    (void)cds_wfcq_enqueue(&q->head, &q->tail, &n->node);
    cxatomic_addu64(&q->count, 1);
}

bool cxlfqueue_push_unique(cxlfqueue* q, void* data) {
    assert(data != NULL); // 队列用 NULL 表示空，不能入队 NULL
    assert(q->set != NULL);
    cxlfqnode* n = (cxlfqnode*)crn_gc_malloc(sizeof(*n));
    assert(n != NULL);
    n->data = data;
    cxlfqueue_ulock(q); // 与 pop 的集合移除成对原子
    if (!cxlfhash_add_unique(q->set, (uint64_t)(uintptr_t)data, data)) {
        cxlfqueue_uunlock(q);
        return false;
    }
    cds_wfcq_node_init(&n->node);
    (void)cds_wfcq_enqueue(&q->head, &q->tail, &n->node);
    cxatomic_addu64(&q->count, 1);
    cxlfqueue_uunlock(q);
    return true;
}

void* cxlfqueue_peek(cxlfqueue* q) {
    if (q->set != NULL) { cxlfqueue_ulock(q); }
    cds_wfcq_dequeue_lock(&q->head, &q->tail);
    struct cds_wfcq_node* cn = __cds_wfcq_first_nonblocking(&q->head, &q->tail);
    cds_wfcq_dequeue_unlock(&q->head, &q->tail);
    if (q->set != NULL) { cxlfqueue_uunlock(q); }
    if (cn == NULL || cn == CDS_WFCQ_WOULDBLOCK) { return NULL; }
    cxlfqnode* n = caa_container_of(cn, cxlfqnode, node);
    return n->data;
}

void* cxlfqueue_pop(cxlfqueue* q) {
    if (q->set != NULL) { cxlfqueue_ulock(q); } // 与 push_unique 成对原子
    struct cds_wfcq_node* cn = __cds_wfcq_dequeue_nonblocking(&q->head, &q->tail);
    if (cn == NULL || cn == CDS_WFCQ_WOULDBLOCK) {
        if (q->set != NULL) { cxlfqueue_uunlock(q); }
        return NULL;
    }
    cxlfqnode* n = caa_container_of(cn, cxlfqnode, node);
    if (q->set != NULL) {
        (void)cxlfhash_remove(q->set, (uint64_t)(uintptr_t)n->data);
    }
    cxatomic_subu64(&q->count, 1);
    if (q->set != NULL) { cxlfqueue_uunlock(q); }
    return n->data;
}

void* cxlfqueue_pop_locked(cxlfqueue* q) {
    assert(q->set == NULL); // 去重队列只支持单消费者 pop
    cds_wfcq_dequeue_lock(&q->head, &q->tail);
    struct cds_wfcq_node* cn = __cds_wfcq_dequeue_nonblocking(&q->head, &q->tail);
    cds_wfcq_dequeue_unlock(&q->head, &q->tail);
    if (cn == NULL || cn == CDS_WFCQ_WOULDBLOCK) { return NULL; }
    cxlfqnode* n = caa_container_of(cn, cxlfqnode, node);
    cxatomic_subu64(&q->count, 1);
    return n->data;
}

bool cxlfqueue_empty(cxlfqueue* q) {
    return cds_wfcq_empty(&q->head, &q->tail);
}

uint64_t cxlfqueue_size(cxlfqueue* q) {
    return cxatomic_getu64(&q->count);
}

#endif
