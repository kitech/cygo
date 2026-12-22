// Windows/其它后端：包装现有 collectc 哈希表（crnmap）。
// 由构建系统在不支持 liburcu 的目标上选择本文件。

#include <assert.h>

#include <collect_cds.h>
#include "coronapriv.h"

#include "cxlfhash.h"

struct cxlfhash {
    crnmap* map;
};

cxlfhash* cxlfhash_new(uint64_t buckets) {
    (void)buckets;
    cxlfhash* ht = (cxlfhash*)crn_gc_malloc(sizeof(*ht));
    assert(ht != nilptr);
    ht->map = crnmap_new_uintptr();
    return ht;
}

void* cxlfhash_get(cxlfhash* ht, uint64_t key) {
    void* val = nilptr;
    crnmap_get(ht->map, (uintptr_t)key, &val);
    return val;
}

bool cxlfhash_add_unique(cxlfhash* ht, uint64_t key, void* val) {
    // 注：contains+add 不是原子的；调用方需保证同 key 的并发插入可接受。
    if (crnmap_contains_key(ht->map, (uintptr_t)key)) { return false; }
    enum cc_stat rv = crnmap_add(ht->map, (uintptr_t)key, val);
    assert(rv == CC_OK);
    return true;
}

void cxlfhash_add(cxlfhash* ht, uint64_t key, void* val) {
    (void)cxlfhash_add_unique(ht, key, val);
}

void* cxlfhash_remove(cxlfhash* ht, uint64_t key) {
    void* val = nilptr;
    enum cc_stat rv = crnmap_remove(ht->map, (uintptr_t)key, &val);
    assert(rv == CC_OK);
    return val;
}

void* cxlfhash_take(cxlfhash* ht) {
    return crnmap_takeone(ht->map);
}

uint64_t cxlfhash_size(cxlfhash* ht) {
    return (uint64_t)crnmap_size(ht->map);
}

typedef struct cxlfhash_iter_ctx {
    cxlfhash_iter_fn fn;
    void* arg;
} cxlfhash_iter_ctx;

static int cxlfhash_iter_tramp(uintptr_t key, void* val, void* arg) {
    cxlfhash_iter_ctx* ctx = (cxlfhash_iter_ctx*)arg;
    return ctx->fn((uint64_t)key, val, ctx->arg);
}

int cxlfhash_foreach(cxlfhash* ht, cxlfhash_iter_fn fn, void* arg) {
    cxlfhash_iter_ctx ctx = { fn, arg };
    if (crnmap_foreach(ht->map, cxlfhash_iter_tramp, &ctx)) { return 0; }

    // trylock 失败：保持旧行为，无锁遍历（与旧 push_other_roots 相同）。
    extern HashTable* crnmap_getraw(crnmap* table);
    HashTable* h = crnmap_getraw(ht->map);
    HashTableIter it;
    TableEntry* te = NULL;
    hashtable_iter_init(&it, h);
    while (hashtable_iter_next(&it, &te) != CC_ITER_END) {
        if (te == NULL) break;
        if (cxlfhash_iter_tramp((uintptr_t)te->key, te->value, &ctx) != 0) break;
    }
    return 0;
}

void cxlfhash_thread_init(void) {}
void cxlfhash_thread_exit(void) {}
void cxlfhash_quiescent(void) {}
