#ifndef _NORO_GC_H_
#define _NORO_GC_H_

#define USE_BDWGC

#ifdef USE_BDWGC

#include <stdint.h>
#include <gc.h>
#if __APPLE__
// #include <gc_mark.h>
typedef void (GC_CALLBACK * GC_push_other_roots_proc)(void);
extern void GC_set_push_other_roots(void*);
extern void* GC_get_push_other_roots(void);
#else
#include <gc/gc_mark.h>
#endif

// gc's states not belongs to struct corona
typedef struct gcstates {
    int eventno;
    int ingclock;
    int incollect;
    int stopworld;
    int stopworld2; // more smaller time scope
    int inmark;
    int inclaim;
    uint64_t stwdanger;  // crn_gc_malloc() attempts during stop-the-world (no overflow)
} gcstates;
extern gcstates crn_gc_states;

extern void GC_push_all_eager(void*, void*);

const char* crn_gc_event_name(GC_EventType evty);
void crn_gc_set_nprocs(int n);


void* crn_gc_malloc(size_t size);
void* crn_gc_realloc(void* ptr, size_t size);
void crn_gc_free(void* ptr);
void crn_gc_free_uncollectable(void* ptr);
void* crn_gc_calloc(size_t n, size_t size);
void* crn_gc_malloc_uncollectable(size_t size);
void crn_set_finalizer(void* ptr, void(*fn)(void* ptr));
void crn_call_with_alloc_lock(void*(*fnptr)(void* arg1), void* arg);

#endif

int crn_gc_ready();

void* crn_raw_malloc(size_t size);
/* void* crn_raw_realloc(void* ptr, size_t size); */
void crn_raw_free(void* ptr);
/* void* crn_raw_calloc(size_t n, size_t size); */

#define crn_malloc_st(/*typedesc*/st) (st*)crn_gc_malloc(sizeof(st))
#define convto(/*typedesc*/ st, /*var*/ var) (st*)(var)

#endif
