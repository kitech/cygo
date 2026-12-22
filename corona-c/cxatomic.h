#ifndef _CXATOMIC_H_
#define _CXATOMIC_H_

// need -std=c11

#include <stdint.h>
#include <stdbool.h>

int cxatomic_addint(int* v, int delta);
int cxatomic_orint(int* v, int bits);
uint32_t cxatomic_addu32(uint32_t* v, uint32_t delta);
uint32_t cxatomic_subu32(uint32_t* v, uint32_t delta);
int32_t cxatomic_addi32(int32_t* v, int32_t delta) ;
uint64_t cxatomic_addu64(uint64_t* v, uint64_t delta);
uint64_t cxatomic_subu64(uint64_t* v, uint64_t delta);
int64_t cxatomic_addi64(int64_t* v, int64_t delta) ;

bool cxatomic_notbool(bool* v) ;
bool cxatomic_casbool(bool* v, bool oldval, bool newval);
bool cxatomic_casint(int* v, int oldval, int newval) ;
bool cxatomic_casu32(uint32_t* v, uint32_t oldval, uint32_t newval) ;
bool cxatomic_casu64(uint64_t* v, uint64_t oldval, uint64_t newval) ;
bool cxatomic_casuptr(uintptr_t* v, uintptr_t oldval, uintptr_t newval) ;
bool cxatomic_casptr(void** v, void* oldval, void* newval) ;
bool cxatomic_casi32(int32_t* v, int32_t oldval, int32_t newval);
bool cxatomic_casi64(int64_t* v, int64_t oldval, int64_t newval) ;

int cxatomic_swapint(int* v0, int newval) ;
uint32_t cxatomic_swapu32(uint32_t* v0, uint32_t newval) ;
uint64_t cxatomic_swapu64(uint64_t* v0, uint64_t newval) ;
uintptr_t cxatomic_swapuptr(uintptr_t* v0, uintptr_t newval) ;
void* cxatomic_swapptr(void** v0, void* newval) ;
int32_t cxatomic_swapi32(int32_t* v0, int32_t newval) ;
int64_t cxatomic_swapi64(int64_t* v0, int64_t newval) ;

void cxatomic_setbool(bool* v, bool val) ;
void cxatomic_setint(int* v, int val) ;
void cxatomic_setu32(uint32_t* v, uint32_t val) ;
void cxatomic_setu64(uint64_t* v, uint64_t val) ;
void cxatomic_setuptr(uintptr_t* v, uintptr_t val) ;
void cxatomic_setptr(void** v, void* val) ;
void cxatomic_seti32(int32_t* v, int32_t val);
void cxatomic_seti64(int64_t* v, int64_t val) ;

bool cxatomic_getbool(bool* v) ;
int cxatomic_getint(int* v) ;
uint32_t cxatomic_getu32(uint32_t* v);
uint64_t cxatomic_getu64(uint64_t* v) ;
uintptr_t cxatomic_getuptr(uintptr_t* v);
void* cxatomic_getptr(void** v) ;
int32_t cxatomic_geti32(int32_t* v) ;
int64_t cxatomic_geti64(int64_t* v) ;

#endif
