#ifndef CXLFQUEUE_H
#define CXLFQUEUE_H

#include <stdbool.h>
#include <stdint.h>

#if !defined(_WIN32)
#include <urcu/wfcqueue.h>
#endif

// 跨平台并发队列：
// - POSIX: liburcu wfcqueue（wait-free 入队，单消费者出队）
// - Windows: 自旋锁 + 单链表
// 可选去重（cxlfqueue_init_unique），用于 runq 这类「同一 key 只排一次」的场景。
// 节点由实现私有管理，不暴露给调用方。

struct cxlfhash;
struct cxlfqnode;

typedef struct cxlfqueue {
#if defined(_WIN32)
    struct {
        struct cxlfqnode* head;
        struct cxlfqnode* tail;
        int lock;
        int ulock;
    };
#else
    struct {
        struct cds_wfcq_head head;
        struct cds_wfcq_tail tail;
        int ulock;
    };
#endif
    struct cxlfhash* set;   // 仅 init_unique 时创建；去重集合，未启用为 NULL
    uint64_t count;         // 近似计数：入/出队与计数更新之间有一个窗口
} cxlfqueue;

cxlfqueue* cxlfqueue_new(void);
cxlfqueue* cxlfqueue_new_unique(void);
void cxlfqueue_free(cxlfqueue* q);
void cxlfqueue_init(cxlfqueue* q);
void cxlfqueue_init_unique(cxlfqueue* q);
void cxlfqueue_destroy(cxlfqueue* q);
void cxlfqueue_push(cxlfqueue* q, void* data);
bool cxlfqueue_push_unique(cxlfqueue* q, void* data);
void* cxlfqueue_peek(cxlfqueue* q);       // 查看队头但不弹出；空队列返回 NULL
void* cxlfqueue_pop(cxlfqueue* q);        // 单消费者；空或需等待返回 NULL
void* cxlfqueue_pop_locked(cxlfqueue* q); // 多消费者（不支持去重队列）
// empty: enqueue 进行中可能短暂为真；生产者完成入队后会 signal，停靠方会被唤醒。
bool cxlfqueue_empty(cxlfqueue* q);
// maybe an atomic opdiff
uint64_t cxlfqueue_size(cxlfqueue* q);

#endif
