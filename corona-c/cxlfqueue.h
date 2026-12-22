#ifndef CXLFQUEUE_H
#define CXLFQUEUE_H

#include <stdbool.h>
#include <stdint.h>

#include "cxlfhash.h"

// 侵入式并发队列：
// - POSIX: liburcu wfcqueue（wait-free 入队，单消费者出队）
// - Windows: 自旋锁 + 单链表
// 可选去重（cxlfqueue_init_unique），用于 runq 这类「同一 key 只排一次」的场景。
// 节点嵌在被排队对象里（fiber / mutex waiter）。

#if !defined(_WIN32)
#include <urcu/wfcqueue.h>
#endif

typedef struct cxlfqueue_node {
#if defined(_WIN32)
    struct cxlfqueue_node* next;
#else
    struct cds_wfcq_node node;
#endif
    uint64_t key; // 去重队列使用
} cxlfqueue_node;

typedef struct cxlfqueue {
#if defined(_WIN32)
    cxlfqueue_node* head;
    cxlfqueue_node* tail;
    int lock;
#else
    struct cds_wfcq_head head;
    struct cds_wfcq_tail tail;
#endif
    cxlfhash* set; // 仅 init_unique 时创建
    uint64_t count; // 近似计数：入/出队与计数更新之间有一个窗口
} cxlfqueue;

void cxlfqueue_init(cxlfqueue* q);
void cxlfqueue_init_unique(cxlfqueue* q);
void cxlfqueue_destroy(cxlfqueue* q);
void cxlfqueue_push(cxlfqueue* q, cxlfqueue_node* n);
bool cxlfqueue_push_unique(cxlfqueue* q, cxlfqueue_node* n);
cxlfqueue_node* cxlfqueue_pop(cxlfqueue* q);        // 单消费者；空或需等待返回 NULL
cxlfqueue_node* cxlfqueue_pop_locked(cxlfqueue* q); // 多消费者
bool cxlfqueue_empty(cxlfqueue* q);
uint64_t cxlfqueue_size(cxlfqueue* q);

#endif
