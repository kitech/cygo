// POSIX 后端：3rdparty/userspace-rcu 的 rculfhash。
// 由构建系统在非 Windows 目标上选择本文件。
//
// 关键：rculfhash 内部的桶数组默认用 libc malloc，BDWGC 看不到它们，
// 于是「桶数组 -> 节点 -> fiber」这条根链会断掉，节点和 fiber 可能被提前回收。
// 这里通过 cds_lfht_new_with_flavor_alloc 把 rculfhash 的内部分配全部改为
// GC 分配，使整条链都在 GC 可扫描内存中。

#include <assert.h>
#include <stddef.h>
#include <urcu-qsbr.h>
#include <urcu/rculfhash.h>

#include "cxlfhash.h"
#include "coronagc.h"
#include "cxatomic.h"

#if defined(USE_BDWGC)
# define CXLF_ALLOC(sz) crn_gc_malloc(sz) // 必须是 GC 可见内存，节点内含 fiber* 根
#else
# define CXLF_ALLOC(sz) calloc(1, (sz))
#endif

typedef struct cxlfnode {
    struct cds_lfht_node node;
    uint64_t key;
    void* val;
} cxlfnode;

struct cxlfhash {
    struct cds_lfht* ht;
    uint64_t count; // 近似计数：表操作与计数更新之间有一个窗口
};

// ---- rculfhash 内部内存：全部走 GC ----
#if defined(USE_BDWGC)
static void* cxlf_ht_malloc(void* state, size_t size) {
    (void)state;
    return crn_gc_malloc(size);
}
static void* cxlf_ht_calloc(void* state, size_t nmemb, size_t size) {
    (void)state;
    return crn_gc_calloc(nmemb, size);
}
static void* cxlf_ht_realloc(void* state, void* ptr, size_t size) {
    (void)state;
    return crn_gc_realloc(ptr, size);
}
static void* cxlf_ht_aligned_alloc(void* state, size_t align, size_t size) {
    (void)state;
    void* p = NULL;
    if (GC_posix_memalign(&p, align, size) != 0) { return NULL; }
    return p;
}
static void cxlf_ht_free(void* state, void* ptr) {
    (void)state;
    // 交给 GC 回收；显式 free 会破坏并发引用的生命周期保证。
    (void)ptr;
}
#else
static void* cxlf_ht_malloc(void* state, size_t size) {
    (void)state;
    return malloc(size);
}
static void* cxlf_ht_calloc(void* state, size_t nmemb, size_t size) {
    (void)state;
    return calloc(nmemb, size);
}
static void* cxlf_ht_realloc(void* state, void* ptr, size_t size) {
    (void)state;
    return realloc(ptr, size);
}
static void* cxlf_ht_aligned_alloc(void* state, size_t align, size_t size) {
    (void)state;
    void* p = NULL;
    if (posix_memalign(&p, align, size) != 0) { return NULL; }
    return p;
}
static void cxlf_ht_free(void* state, void* ptr) {
    (void)state;
    free(ptr);
}
#endif

static const struct cds_lfht_alloc cxlfhash_ht_alloc = {
    .malloc = cxlf_ht_malloc,
    .calloc = cxlf_ht_calloc,
    .realloc = cxlf_ht_realloc,
    .aligned_alloc = cxlf_ht_aligned_alloc,
    .free = cxlf_ht_free,
    .state = NULL,
};

static unsigned long cxlfhash_hash64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return (unsigned long)k;
}

static int cxlfhash_match(struct cds_lfht_node* node, const void* key) {
    cxlfnode* n = cds_lfht_entry(node, cxlfnode, node);
    return n->key == (uint64_t)(uintptr_t)key;
}

cxlfhash* cxlfhash_new(uint64_t buckets) {
    cxlfhash* ht = (cxlfhash*)CXLF_ALLOC(sizeof(*ht));
    assert(ht != NULL);
    unsigned long init = buckets > 0 ? (unsigned long)buckets : 64;
    ht->ht = cds_lfht_new_with_flavor_alloc(init, 1, 0, CDS_LFHT_AUTO_RESIZE,
                                           &rcu_flavor, &cxlfhash_ht_alloc, NULL);
    assert(ht->ht != NULL);
    return ht;
}

void cxlfhash_add(cxlfhash* ht, uint64_t key, void* val) {
    cxlfnode* n = (cxlfnode*)CXLF_ALLOC(sizeof(*n));
    assert(n != NULL);
    n->key = key;
    n->val = val;
    struct cds_lfht_node* old = cds_lfht_add_unique(ht->ht,
        cxlfhash_hash64(key), cxlfhash_match, (void*)(uintptr_t)key, &n->node);
    if (old == &n->node) {
        cxatomic_addu64(&ht->count, 1);
    }
    // 已存在：保留原值；n 未发布，交给 GC 回收
}

void* cxlfhash_get(cxlfhash* ht, uint64_t key) {
    struct cds_lfht_iter iter;
    void* val = NULL;
    rcu_read_lock();
    cds_lfht_lookup(ht->ht, cxlfhash_hash64(key), cxlfhash_match,
                    (void*)(uintptr_t)key, &iter);
    cxlfnode* n = cds_lfht_entry(cds_lfht_iter_get_node(&iter), cxlfnode, node);
    if (n != NULL) { val = n->val; }
    rcu_read_unlock();
    return val;
}

void* cxlfhash_remove(cxlfhash* ht, uint64_t key) {
    struct cds_lfht_iter iter;
    void* val = NULL;
    rcu_read_lock();
    cds_lfht_lookup(ht->ht, cxlfhash_hash64(key), cxlfhash_match,
                    (void*)(uintptr_t)key, &iter);
    struct cds_lfht_node* nd = cds_lfht_iter_get_node(&iter);
    if (nd != NULL) {
        cxlfnode* n = cds_lfht_entry(nd, cxlfnode, node);
        val = n->val;
        int rv = cds_lfht_del(ht->ht, nd);
        assert(rv == 0);
        if (rv == 0) { cxatomic_subu64(&ht->count, 1); }
    }
    rcu_read_unlock();
    return val;
}

void* cxlfhash_take(cxlfhash* ht) {
    struct cds_lfht_iter iter;
    void* val = NULL;
    rcu_read_lock();
    cds_lfht_first(ht->ht, &iter);
    struct cds_lfht_node* nd = cds_lfht_iter_get_node(&iter);
    if (nd != NULL) {
        cxlfnode* n = cds_lfht_entry(nd, cxlfnode, node);
        val = n->val;
        int rv = cds_lfht_del(ht->ht, nd);
        assert(rv == 0);
        if (rv == 0) { cxatomic_subu64(&ht->count, 1); }
    }
    rcu_read_unlock();
    return val;
}

uint64_t cxlfhash_size(cxlfhash* ht) {
    return cxatomic_getu64(&ht->count);
}

int cxlfhash_foreach(cxlfhash* ht, cxlfhash_iter_fn fn, void* arg) {
    struct cds_lfht_iter iter;
    cxlfnode* n;
    rcu_read_lock();
    cds_lfht_for_each_entry(ht->ht, &iter, n, node) {
        if (fn(n->key, n->val, arg) != 0) { break; }
    }
    rcu_read_unlock();
    return 0;
}

void cxlfhash_thread_init(void) { rcu_register_thread(); }
void cxlfhash_thread_exit(void) { rcu_unregister_thread(); }
void cxlfhash_quiescent(void) { rcu_quiescent_state(); }
