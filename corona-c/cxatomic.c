#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>

#include "cxatomic.h"

#define cxatomic_byptr(typ, lftvar, rgtvar) _Atomic(typ)* lftvar = (_Atomic(typ)*)rgtvar

int cxatomic_addint(int* v, int delta) {
    cxatomic_byptr(int, vp, v);
    return atomic_fetch_add(vp, delta);
}

int cxatomic_orint(int* v, int bits) {
    cxatomic_byptr(int, vp, v);
    return atomic_fetch_or(vp, bits);
}
uint32_t cxatomic_addu32(uint32_t* v, uint32_t delta) {
    cxatomic_byptr(uint32_t, vp, v);
    return atomic_fetch_add(vp, delta);
}
uint32_t cxatomic_subu32(uint32_t* v, uint32_t delta) {
    cxatomic_byptr(uint32_t, vp, v);
    return atomic_fetch_sub(vp, delta);
}
int32_t cxatomic_addi32(int32_t* v, int32_t delta) {
    cxatomic_byptr(int32_t, vp, v);
    return atomic_fetch_add(vp, delta);
}
uint64_t cxatomic_addu64(uint64_t* v, uint64_t delta) {
    // fix: error: address argument to atomic operation must be a pointer to _Atomic type
    cxatomic_byptr(uint64_t, vp, v);
    return atomic_fetch_add(vp, delta);
}

uint64_t cxatomic_subu64(uint64_t* v, uint64_t delta) {
    cxatomic_byptr(uint64_t, vp, v);
    return atomic_fetch_sub(vp, delta);
}
int64_t cxatomic_addi64(int64_t* v, int64_t delta) {
    cxatomic_byptr(int64_t, vp, v);
    return atomic_fetch_add(vp, delta);
}

bool cxatomic_notbool(bool* v) {
    cxatomic_byptr(bool, vp, v);
    // was: expected pointed at the target itself, plus a non-atomic read
    // racing with the CAS. proper CAS loop, returns the flipped value
    for (;;) {
        bool tv = atomic_load(vp);
        bool want = !tv;
        if (atomic_compare_exchange_strong(vp, &tv, want)) { return want; }
    }
}

bool cxatomic_casbool(bool* v, bool oldval, bool newval) {
    cxatomic_byptr(bool, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casint(int* v, int oldval, int newval) {
    cxatomic_byptr(int, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casu32(uint32_t* v, uint32_t oldval, uint32_t newval) {
    cxatomic_byptr(uint32_t, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casu64(uint64_t* v, uint64_t oldval, uint64_t newval) {
    cxatomic_byptr(uint64_t, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casuptr(uintptr_t* v, uintptr_t oldval, uintptr_t newval) {
    cxatomic_byptr(uintptr_t, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casptr(void** v, void* oldval, void* newval) {
    cxatomic_byptr(void*, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casi32(int32_t* v, int32_t oldval, int32_t newval) {
    cxatomic_byptr(int32_t, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}
bool cxatomic_casi64(int64_t* v, int64_t oldval, int64_t newval) {
    cxatomic_byptr(int64_t, vp, v);
    return atomic_compare_exchange_strong(vp, &oldval, newval);
}

int cxatomic_swapint(int* v0, int newval) {
    cxatomic_byptr(int, vp, v0);
    return atomic_exchange(vp, newval);
}
uint32_t cxatomic_swapu32(uint32_t* v0, uint32_t newval) {
    cxatomic_byptr(uint32_t, vp, v0);
    return atomic_exchange(vp, newval);
}
uint64_t cxatomic_swapu64(uint64_t* v0, uint64_t newval) {
    cxatomic_byptr(uint64_t, vp, v0);
    return atomic_exchange(vp, newval);
}
uintptr_t cxatomic_swapuptr(uintptr_t* v0, uintptr_t newval) {
    cxatomic_byptr(uintptr_t, vp, v0);
    return atomic_exchange(vp, newval);
}
void* cxatomic_swapptr(void** v0, void* newval) {
    cxatomic_byptr(void*, vp, v0);
    return atomic_exchange(vp, newval);
}
int32_t cxatomic_swapi32(int32_t* v0, int32_t newval) {
    cxatomic_byptr(int32_t, vp, v0);
    return atomic_exchange(vp, newval);
}
int64_t cxatomic_swapi64(int64_t* v0, int64_t newval) {
    cxatomic_byptr(int64_t, vp, v0);
    return atomic_exchange(vp, newval);
}

void cxatomic_setbool(bool* v, bool val) {
    cxatomic_byptr(bool, vp, v);
    atomic_store(vp, val);
}
void cxatomic_setint(int* v, int val) {
    cxatomic_byptr(int, vp, v);
    atomic_store(vp, val);
}
void cxatomic_setu32(uint32_t* v, uint32_t val) {
    cxatomic_byptr(uint32_t, vp, v);
    atomic_store(vp, val);
}
void cxatomic_setu64(uint64_t* v, uint64_t val) {
    cxatomic_byptr(uint64_t, vp, v);
    atomic_store(vp, val);
}
void cxatomic_setuptr(uintptr_t* v, uintptr_t val) {
    cxatomic_byptr(uintptr_t, vp, v);
    atomic_store(vp, val);
}
void cxatomic_setptr(void** v, void* val) {
    cxatomic_byptr(void*, vp, v);
    atomic_store(vp, val);
}
void cxatomic_seti32(int32_t* v, int32_t val) {
    cxatomic_byptr(int32_t, vp, v);
    atomic_store(vp, val);
}
void cxatomic_seti64(int64_t* v, int64_t val) {
    cxatomic_byptr(int64_t, vp, v);
    atomic_store(vp, val);
}

bool cxatomic_getbool(bool* v) {
    cxatomic_byptr(bool, vp, v);
    return atomic_load(vp);
}
int cxatomic_getint(int* v) {
    cxatomic_byptr(int, vp, v);
    return atomic_load(vp);
}
uint32_t cxatomic_getu32(uint32_t* v) {
    cxatomic_byptr(uint32_t, vp, v);
    return atomic_load(vp);
}
uint64_t cxatomic_getu64(uint64_t* v) {
    cxatomic_byptr(uint64_t, vp, v);
    return atomic_load(vp);
}
uintptr_t cxatomic_getuptr(uintptr_t* v) {
    cxatomic_byptr(uintptr_t, vp, v);
    return atomic_load(vp);
}
void* cxatomic_getptr(void** v) {
    cxatomic_byptr(void*, vp, v);
    return atomic_load(vp);
}
int32_t cxatomic_geti32(int32_t* v) {
    cxatomic_byptr(int32_t, vp, v);
    return atomic_load(vp);
}
int64_t cxatomic_geti64(int64_t* v) {
    cxatomic_byptr(int64_t, vp, v);
    return atomic_load(vp);
}
