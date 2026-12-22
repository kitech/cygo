#ifndef CXLFHASH_H
#define CXLFHASH_H

#include <stdbool.h>
#include <stdint.h>

// 统一哈希表接口：
// - POSIX(USE_RCULFHASH): 3rdparty/userspace-rcu 的 rculfhash
// - 其它(Windows): collectc 哈希表（crnmap）
//
// key 与计数统一使用 64 位。add 语义与 add_unique 一致：key 已存在时保留原值。
typedef struct cxlfhash cxlfhash;

typedef int (*cxlfhash_iter_fn)(uint64_t key, void* val, void* arg);

cxlfhash* cxlfhash_new(uint64_t buckets);
void* cxlfhash_get(cxlfhash* ht, uint64_t key);
void cxlfhash_add(cxlfhash* ht, uint64_t key, void* val);
bool cxlfhash_add_unique(cxlfhash* ht, uint64_t key, void* val); // true=本次新增
void* cxlfhash_remove(cxlfhash* ht, uint64_t key);
void* cxlfhash_take(cxlfhash* ht);
uint64_t cxlfhash_size(cxlfhash* ht);
int cxlfhash_foreach(cxlfhash* ht, cxlfhash_iter_fn fn, void* arg);

// RCU 生命周期钩子（非 RCU 后端为空操作）
void cxlfhash_thread_init(void);
void cxlfhash_thread_exit(void);
void cxlfhash_quiescent(void);

#endif
