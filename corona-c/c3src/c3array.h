// c3array.h — C3 implementation of collectc array.h (same params/returns).
#ifndef C3ARRAY_H
#define C3ARRAY_H

#include <stdbool.h>
#include <stddef.h>
#include "collectc/array.h"

typedef struct c3array_s C3Array;

enum cc_stat c3array_new             (C3Array **out);
enum cc_stat c3array_new_conf        (ArrayConf const * const conf, C3Array **out);
void         c3array_conf_init       (ArrayConf *conf);

void         c3array_destroy         (C3Array *ar);
void         c3array_destroy_cb      (C3Array *ar, void (*cb) (void*));

enum cc_stat c3array_add             (C3Array *ar, void *element);
enum cc_stat c3array_add_at          (C3Array *ar, void *element, size_t index);
enum cc_stat c3array_replace_at      (C3Array *ar, void *element, size_t index, void **out);
enum cc_stat c3array_swap_at         (C3Array *ar, size_t index1, size_t index2);

enum cc_stat c3array_remove          (C3Array *ar, void *element, void **out);
enum cc_stat c3array_remove_at       (C3Array *ar, size_t index, void **out);
enum cc_stat c3array_remove_last     (C3Array *ar, void **out);
void         c3array_remove_all      (C3Array *ar);
void         c3array_remove_all_free (C3Array *ar);

enum cc_stat c3array_get_at          (C3Array *ar, size_t index, void **out);
enum cc_stat c3array_get_last        (C3Array *ar, void **out);

enum cc_stat c3array_subarray        (C3Array *ar, size_t from, size_t to, C3Array **out);
enum cc_stat c3array_copy_shallow    (C3Array *ar, C3Array **out);
enum cc_stat c3array_copy_deep       (C3Array *ar, void *(*cp) (void*), C3Array **out);

void         c3array_reverse_        (C3Array *ar);
enum cc_stat c3array_trim_capacity   (C3Array *ar);

size_t       c3array_contains        (C3Array *ar, void *element);
size_t       c3array_contains_value  (C3Array *ar, void *element, int (*cmp) (const void*, const void*));
size_t       c3array_size            (C3Array *ar);
size_t       c3array_capacity        (C3Array *ar);

enum cc_stat c3array_index_of        (C3Array *ar, void *element, size_t *index);
void         c3array_sort            (C3Array *ar, int (*cmp) (const void*, const void*));

void         c3array_map             (C3Array *ar, void (*fn) (void*));
void         c3array_reduce          (C3Array *ar, void (*fn) (void*, void*, void*), void *result);

enum cc_stat c3array_filter_mut      (C3Array *ar, bool (*predicate) (const void*));
enum cc_stat c3array_filter          (C3Array *ar, bool (*predicate) (const void*), C3Array **out);

void         c3array_iter_init       (ArrayIter *iter, C3Array *ar);
enum cc_stat c3array_iter_next       (ArrayIter *iter, void **out);
enum cc_stat c3array_iter_remove     (ArrayIter *iter, void **out);
enum cc_stat c3array_iter_add        (ArrayIter *iter, void *element);
enum cc_stat c3array_iter_replace    (ArrayIter *iter, void *element, void **out);
size_t       c3array_iter_index      (ArrayIter *iter);

void         c3array_zip_iter_init   (ArrayZipIter *iter, C3Array *a1, C3Array *a2);
enum cc_stat c3array_zip_iter_next   (ArrayZipIter *iter, void **out1, void **out2);
enum cc_stat c3array_zip_iter_add    (ArrayZipIter *iter, void *e1, void *e2);
enum cc_stat c3array_zip_iter_remove (ArrayZipIter *iter, void **out1, void **out2);
enum cc_stat c3array_zip_iter_replace(ArrayZipIter *iter, void *e1, void *e2, void **out1, void **out2);
size_t       c3array_zip_iter_index  (ArrayZipIter *iter);

const void* const* c3array_get_buffer(C3Array *ar);

#endif /* C3ARRAY_H */
