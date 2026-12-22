#include <assert.h>

#include "cxlfqueue.h"

#if defined(_WIN32)

#include "cxatomic.h"

void cxlfqueue_init(cxlfqueue* q) {
    q->head = NULL;
    q->tail = NULL;
    q->lock = 0;
    q->set = NULL;
    q->count = 0;
}

void cxlfqueue_init_unique(cxlfqueue* q) {
    cxlfqueue_init(q);
    q->set = cxlfhash_new(1024);
}

void cxlfqueue_destroy(cxlfqueue* q) {
    q->head = NULL;
    q->tail = NULL;
    q->count = 0;
}

static void cxlfqueue_lock(cxlfqueue* q) {
    while (!cxatomic_casint(&q->lock, 0, 1)) { }
}

static void cxlfqueue_unlock(cxlfqueue* q) {
    cxatomic_setint(&q->lock, 0);
}

static void cxlfqueue_enq(cxlfqueue* q, cxlfqueue_node* n) {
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

static cxlfqueue_node* cxlfqueue_deq(cxlfqueue* q) {
    cxlfqueue_node* n = q->head;
    if (n == NULL) { return NULL; }
    q->head = n->next;
    if (q->head == NULL) { q->tail = NULL; }
    n->next = NULL;
    q->count--;
    return n;
}

void cxlfqueue_push(cxlfqueue* q, cxlfqueue_node* n) {
    cxlfqueue_lock(q);
    cxlfqueue_enq(q, n);
    cxlfqueue_unlock(q);
}

bool cxlfqueue_push_unique(cxlfqueue* q, cxlfqueue_node* n) {
    assert(q->set != NULL);
    if (!cxlfhash_add_unique(q->set, n->key, n)) { return false; }
    cxlfqueue_lock(q);
    cxlfqueue_enq(q, n);
    cxlfqueue_unlock(q);
    return true;
}

cxlfqueue_node* cxlfqueue_pop(cxlfqueue* q) {
    cxlfqueue_lock(q);
    cxlfqueue_node* n = cxlfqueue_deq(q);
    cxlfqueue_unlock(q);
    if (n != NULL && q->set != NULL) { cxlfhash_remove(q->set, n->key); }
    return n;
}

cxlfqueue_node* cxlfqueue_pop_locked(cxlfqueue* q) {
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

#include "cxatomic.h"

void cxlfqueue_init(cxlfqueue* q) {
    cds_wfcq_init(&q->head, &q->tail);
    q->set = NULL;
    q->count = 0;
}

void cxlfqueue_init_unique(cxlfqueue* q) {
    cxlfqueue_init(q);
    q->set = cxlfhash_new(1024);
}

void cxlfqueue_destroy(cxlfqueue* q) {
    cds_wfcq_destroy(&q->head, &q->tail);
}

void cxlfqueue_push(cxlfqueue* q, cxlfqueue_node* n) {
    (void)cds_wfcq_enqueue(&q->head, &q->tail, &n->node);
    cxatomic_addu64(&q->count, 1);
}

bool cxlfqueue_push_unique(cxlfqueue* q, cxlfqueue_node* n) {
    assert(q->set != NULL);
    if (!cxlfhash_add_unique(q->set, n->key, n)) { return false; }
    (void)cds_wfcq_enqueue(&q->head, &q->tail, &n->node);
    cxatomic_addu64(&q->count, 1);
    return true;
}

cxlfqueue_node* cxlfqueue_pop(cxlfqueue* q) {
    struct cds_wfcq_node* cn = __cds_wfcq_dequeue_nonblocking(&q->head, &q->tail);
    if (cn == CDS_WFCQ_WOULDBLOCK) { return NULL; }
    cxlfqueue_node* n = caa_container_of(cn, cxlfqueue_node, node);
    if (q->set != NULL) { cxlfhash_remove(q->set, n->key); }
    cxatomic_subu64(&q->count, 1);
    return n;
}

cxlfqueue_node* cxlfqueue_pop_locked(cxlfqueue* q) {
    cds_wfcq_dequeue_lock(&q->head, &q->tail);
    struct cds_wfcq_node* cn = __cds_wfcq_dequeue_nonblocking(&q->head, &q->tail);
    cds_wfcq_dequeue_unlock(&q->head, &q->tail);
    if (cn == CDS_WFCQ_WOULDBLOCK) { return NULL; }
    cxlfqueue_node* n = caa_container_of(cn, cxlfqueue_node, node);
    if (q->set != NULL) { cxlfhash_remove(q->set, n->key); }
    cxatomic_subu64(&q->count, 1);
    return n;
}

bool cxlfqueue_empty(cxlfqueue* q) {
    return cds_wfcq_empty(&q->head, &q->tail);
}

uint64_t cxlfqueue_size(cxlfqueue* q) {
    return cxatomic_getu64(&q->count);
}

#endif
