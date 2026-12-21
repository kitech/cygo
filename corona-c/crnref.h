// crnref.h - 通用原子引用计数。
//
// 只提供 init/inc/dec，底层走 cxatomic.h 的封装（seq_cst，语义正确）。
// 暂不接入任何运行时路径，仅供后续 evdata / fiber 生命周期改造使用。
//
// 内存序约定（与 Boost/Arc/GLib 一致）：
//  - inc: fetch_add(relaxed) 即可，新引用只能从已有引用派生；
//  - dec: fetch_sub(release)，最后一个引用需要 acquire 语义后才能销毁。
//    cxatomic.h 封装默认 seq_cst，已强于该要求，无需额外 fence。
//
// 使用契约：
//  1. crn_ref_inc() 只能由已持有引用的一方调用（或处于对象属主的临界区）。
//  2. 计数归零后对象不可复活。
//  3. crn_ref_dec() 返回 true 的一方负责销毁对象，且必须在临界区之外销毁。
//  4. 只能通过本头文件的访问器操作计数，禁止直接读写 value。
#ifndef _CRN_REF_H_
#define _CRN_REF_H_

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h> // abort

#include "cxatomic.h"

typedef struct crn_refcnt { uint32_t value; } crn_refcnt;

// 始终生效的检查：不能依赖 assert（NDEBUG 下会消失）。
#define CRN_REF_CHECK(c) do { if (!(c)) { abort(); } } while (0)

static inline void crn_ref_init(crn_refcnt* r) {
    cxatomic_setu32(&r->value, 1u); // 创建者持有第一个引用
}
static inline void crn_ref_inc(crn_refcnt* r) {
    uint32_t old = cxatomic_addu32(&r->value, 1u);
    CRN_REF_CHECK(old != 0u);        // 禁止从 0 复活
    CRN_REF_CHECK(old != UINT32_MAX); // 防溢出
}
static inline bool crn_ref_dec(crn_refcnt* r) {
    uint32_t old = cxatomic_subu32(&r->value, 1u);
    CRN_REF_CHECK(old != 0u); // 下溢 = double release
    return old == 1u;        // true = 最后一个引用，调用方负责销毁
}

#endif
