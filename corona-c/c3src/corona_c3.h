// corona_c3.h — C declarations for the C3 C-ABI demo functions.
#ifndef CORONA_C3_H
#define CORONA_C3_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

const char* crn_c3_hello(void);
int32_t crn_c3_add(int32_t a, int32_t b);
uint64_t crn_c3_fib(uint32_t n);
int64_t crn_c3_sum(const int32_t* ptr, size_t len);
bool crn_c3_is_sorted(const int32_t* ptr, size_t len);
size_t crn_c3_banner(char* buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
