// corona_c3.c3 — C3 port of zigsrc/corona_zig.zig.
//
// Exports the same two C-ABI groups with distinct prefixes so that C3, Zig and
// cltc objects may coexist in one link:
//   crn_c3_*   demo functions
//   c3array_*  collectc array.h semantics
//
// Built with `c3c static-lib --reloc=pic -o crn_c3_demo corona_c3.c3`.

module corona_c3;

import std::collections::list;
import std::core::mem::alloc;

alias AllocFn = fn void*(usz);
alias CallocFn = fn void*(usz, usz);
alias FreeFn = fn void(void*);

alias CompareFn = fn int(void*, void*);
alias PredFn = fn bool(void*);
alias MapFn = fn void(void*);
alias ReduceFn = fn void(void*, void*, void*);
alias CpFn = fn void*(void*);
alias SortFn = fn int(void*, void*);

extern fn void* c3_malloc(usz size) @cname("malloc");
extern fn void* c3_calloc(usz count, usz size) @cname("calloc");
extern fn void c3_free(void* ptr) @cname("free");
extern fn void c3_qsort(void* base, usz count, usz size, SortFn cmp) @cname("qsort");

const ZString VERSION = "0.1.0";

const CInt CC_OK = 0;
const CInt CC_ERR_ALLOC = 1;
const CInt CC_ERR_INVALID_CAPACITY = 2;
const CInt CC_ERR_INVALID_RANGE = 3;
const CInt CC_ERR_MAX_CAPACITY = 4;
const CInt CC_ERR_VALUE_NOT_FOUND = 7;
const CInt CC_ERR_OUT_OF_RANGE = 8;
const CInt CC_ITER_END = 9;

const usz CC_MAX_ELEMENTS = usz::max - 1;
const usz ZA_DEFAULT_CAPACITY = 8;
const float ZA_DEFAULT_EXP = 2.0f;

struct ArrayConf {
    usz capacity;
    float exp_factor;
    AllocFn mem_alloc;
    CallocFn mem_calloc;
    FreeFn mem_free;
}

struct ArrayIter {
    void* ar;
    usz index;
    bool last_removed;
}

struct ArrayZipIter {
    void* ar1;
    void* ar2;
    usz index;
    bool last_removed;
}

// Allocator adapter over the C callbacks stored in the array.
struct CAlloc (Allocator) @private {
    AllocFn am;
    FreeFn fm;
    usz last_size;
}

fn void*? CAlloc.acquire(&self, sz size, AllocInitType init_type, sz alignment) @dynamic
{
    if (alignment > mem::DEFAULT_MEM_ALIGNMENT) return mem::OUT_OF_MEMORY~;
    if (size <= 0) return mem::INVALID_ALLOC_SIZE~;
    void* p = self.am((usz)size);
    if (!p) return mem::OUT_OF_MEMORY~;
    if (init_type == ZERO) mem::set(p, 0, size, mem::DEFAULT_MEM_ALIGNMENT);
    self.last_size = (usz)size;
    return p;
}

fn void*? CAlloc.resize(&self, void* ptr, sz new_size, sz alignment) @dynamic
{
    if (alignment > mem::DEFAULT_MEM_ALIGNMENT) return mem::OUT_OF_MEMORY~;
    if (new_size <= 0) return mem::INVALID_ALLOC_SIZE~;
    void* p = self.am((usz)new_size);
    if (!p) return mem::OUT_OF_MEMORY~;
    if (self.last_size > 0)
    {
        usz n = self.last_size < (usz)new_size ? self.last_size : (usz)new_size;
        mem::copy(p, ptr, (sz)n, mem::DEFAULT_MEM_ALIGNMENT, mem::DEFAULT_MEM_ALIGNMENT);
    }
    self.fm(ptr);
    self.last_size = (usz)new_size;
    return p;
}

fn void CAlloc.release(&self, void* ptr, bool aligned) @dynamic
{
    self.fm(ptr);
}

struct C3Array {
    List{void*} items;
    CAlloc ca;
    float exp;
    AllocFn am;
    CallocFn cm;
    FreeFn fm;
}

fn void* dAlloc(usz n) @private { return c3_malloc(n); }
fn void* dCalloc(usz n, usz size) @private { return c3_calloc(n, size); }
fn void dFree(void* p) @private { c3_free(p); }

fn C3Array* aOf(void* p) @private { return (C3Array*)p; }

fn void aInitAllocator(C3Array* a) @private
{
    a.ca.am = a.am;
    a.ca.fm = a.fm;
    a.ca.last_size = 0;
    a.items.allocator = (Allocator)&a.ca;
    a.items.size = 0;
    a.items.capacity = 0;
    a.items.entries = null;
}

fn CInt aReserve(C3Array* a, usz newcap) @private
{
    if (newcap <= (usz)a.items.capacity) return CC_OK;
    if (try void* p = alloc::realloc_try(a.items.allocator, a.items.entries,
            (sz)(newcap * void*::size)))
    {
        a.items.entries = (void**)p;
        a.items.capacity = (sz)newcap;
        return CC_OK;
    }
    return CC_ERR_ALLOC;
}

fn CInt aExpand(C3Array* a) @private
{
    usz cap = (usz)a.items.capacity;
    if (cap == CC_MAX_ELEMENTS) return CC_ERR_MAX_CAPACITY;
    double d = (double)cap * (double)a.exp;
    usz ncap = (usz)d;
    if (ncap <= cap) ncap = cap + 1;
    if (ncap >= CC_MAX_ELEMENTS) ncap = CC_MAX_ELEMENTS;
    return aReserve(a, ncap);
}

fn CInt aRemoveAt(C3Array* a, usz idx, void** out) @private
{
    if (idx >= (usz)a.items.size) return CC_ERR_OUT_OF_RANGE;
    if (out) *out = a.items.get((sz)idx);
    a.items.remove_at((sz)idx);
    return CC_OK;
}

fn CInt aNewLike(C3Array* src, C3Array** out) @private
{
    if (!out) return CC_ERR_ALLOC;
    *out = null;
    ArrayConf conf = {
        .capacity = (usz)aCapacity(src),
        .exp_factor = src.exp,
        .mem_alloc = src.am,
        .mem_calloc = src.cm,
        .mem_free = src.fm,
    };
    if (conf.capacity == 0) conf.capacity = ZA_DEFAULT_CAPACITY;
    return c3array_new_conf(&conf, out);
}

fn usz aCapacity(C3Array* a) @private
{
    return a ? (usz)a.items.capacity : 0;
}

// ---- demo functions -------------------------------------------------------

fn ZString crn_c3_hello() @export("crn_c3_hello")
{
    return "hello from c3";
}

fn CInt crn_c3_add(CInt a, CInt b) @export("crn_c3_add")
{
    return a + b;
}

fn ulong crn_c3_fib(uint n) @export("crn_c3_fib")
{
    if (n > 92) return ulong::max;
    ulong a = 0;
    ulong b = 1;
    uint i = 0;
    while (i < n)
    {
        ulong t = a + b;
        a = b;
        b = t;
        i++;
    }
    return a;
}

fn long crn_c3_sum(CInt* ptr, usz len) @export("crn_c3_sum")
{
    long s = 0;
    for (usz i = 0; i < len; i++) s += (long)ptr[i];
    return s;
}

fn bool crn_c3_is_sorted(CInt* ptr, usz len) @export("crn_c3_is_sorted")
{
    if (len < 2) return true;
    for (usz i = 1; i < len; i++)
    {
        if (ptr[i - 1] > ptr[i]) return false;
    }
    return true;
}

fn usz crn_c3_banner(char* buf, usz cap) @export("crn_c3_banner")
{
    if (!buf || cap == 0) return 0;
    char[] text = "corona-c3/0.1.0";
    usz n = text.len;
    if (n > cap - 1) n = cap - 1;
    mem::copy(buf, text.ptr, (sz)n, mem::DEFAULT_MEM_ALIGNMENT, mem::DEFAULT_MEM_ALIGNMENT);
    buf[n] = 0;
    return n;
}

// ---- array configuration / construction ----------------------------------

fn void c3array_conf_init(ArrayConf* conf) @export("c3array_conf_init")
{
    if (!conf) return;
    *conf = {
        .capacity = ZA_DEFAULT_CAPACITY,
        .exp_factor = ZA_DEFAULT_EXP,
        .mem_alloc = null,
        .mem_calloc = null,
        .mem_free = null,
    };
}

fn CInt c3array_new_conf(ArrayConf* conf, C3Array** out) @export("c3array_new_conf")
{
    if (!out) return CC_ERR_ALLOC;
    *out = null;
    ArrayConf cfg = {
        .capacity = ZA_DEFAULT_CAPACITY,
        .exp_factor = ZA_DEFAULT_EXP,
        .mem_alloc = null,
        .mem_calloc = null,
        .mem_free = null,
    };
    if (conf) cfg = *conf;
    AllocFn am = cfg.mem_alloc ? cfg.mem_alloc : &dAlloc;
    CallocFn cm = cfg.mem_calloc ? cfg.mem_calloc : &dCalloc;
    FreeFn fm = cfg.mem_free ? cfg.mem_free : &dFree;
    float exp = cfg.exp_factor;
    if (!(exp > 1)) exp = ZA_DEFAULT_EXP;
    usz cap = cfg.capacity;
    if (cap == 0) return CC_ERR_INVALID_CAPACITY;
    if ((double)exp >= (double)(CC_MAX_ELEMENTS / cap)) return CC_ERR_INVALID_CAPACITY;

    void* raw = cm(1, (usz)C3Array::size);
    if (!raw) return CC_ERR_ALLOC;
    C3Array* a = (C3Array*)raw;
    mem::set(a, 0, (sz)C3Array::size, mem::DEFAULT_MEM_ALIGNMENT);
    a.am = am;
    a.cm = cm;
    a.fm = fm;
    a.exp = exp;
    aInitAllocator(a);
    CInt r = aReserve(a, cap);
    if (r != CC_OK)
    {
        fm(raw);
        return r;
    }
    *out = a;
    return CC_OK;
}

fn CInt c3array_new(C3Array** out) @export("c3array_new")
{
    return c3array_new_conf(null, out);
}

fn void c3array_destroy(C3Array* a) @export("c3array_destroy")
{
    if (!a) return;
    a.items.free();
    a.fm(a);
}

fn void c3array_destroy_cb(C3Array* a, MapFn cb) @export("c3array_destroy_cb")
{
    if (!a) return;
    if (cb)
    {
        for (usz i = 0; i < (usz)a.items.size; i++) cb(a.items.get((sz)i));
    }
    c3array_destroy(a);
}

// ---- element operations ---------------------------------------------------

fn CInt c3array_add(C3Array* a, void* e) @export("c3array_add")
{
    if (!a) return CC_ERR_ALLOC;
    if ((usz)a.items.size == CC_MAX_ELEMENTS) return CC_ERR_MAX_CAPACITY;
    if (a.items.size >= a.items.capacity)
    {
        CInt r = aExpand(a);
        if (r != CC_OK) return r;
    }
    a.items.push(e);
    return CC_OK;
}

fn CInt c3array_add_at(C3Array* a, void* e, usz idx) @export("c3array_add_at")
{
    if (!a) return CC_ERR_ALLOC;
    if (idx > (usz)a.items.size) return CC_ERR_OUT_OF_RANGE;
    if ((usz)a.items.size == CC_MAX_ELEMENTS) return CC_ERR_MAX_CAPACITY;
    if (a.items.size >= a.items.capacity)
    {
        CInt r = aExpand(a);
        if (r != CC_OK) return r;
    }
    a.items.insert_at((sz)idx, e);
    return CC_OK;
}

fn CInt c3array_replace_at(C3Array* a, void* e, usz idx, void** out) @export("c3array_replace_at")
{
    if (!a) return CC_ERR_ALLOC;
    if (idx >= (usz)a.items.size) return CC_ERR_OUT_OF_RANGE;
    if (out) *out = a.items.get((sz)idx);
    a.items.set((sz)idx, e);
    return CC_OK;
}

fn CInt c3array_swap_at(C3Array* a, usz i1, usz i2) @export("c3array_swap_at")
{
    if (!a) return CC_ERR_ALLOC;
    if (i1 >= (usz)a.items.size || i2 >= (usz)a.items.size) return CC_ERR_OUT_OF_RANGE;
    a.items.swap((sz)i1, (sz)i2);
    return CC_OK;
}

fn CInt c3array_remove_at(C3Array* a, usz idx, void** out) @export("c3array_remove_at")
{
    if (!a) return CC_ERR_ALLOC;
    return aRemoveAt(a, idx, out);
}

fn CInt c3array_remove(C3Array* a, void* e, void** out) @export("c3array_remove")
{
    if (!a) return CC_ERR_ALLOC;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        if (a.items.get((sz)i) == e) return aRemoveAt(a, i, out);
    }
    return CC_ERR_VALUE_NOT_FOUND;
}

fn CInt c3array_remove_last(C3Array* a, void** out) @export("c3array_remove_last")
{
    if (!a) return CC_ERR_ALLOC;
    if (a.items.size == 0) return CC_ERR_VALUE_NOT_FOUND;
    if (try void* v = a.items.pop())
    {
        if (out) *out = v;
        return CC_OK;
    }
    return CC_ERR_VALUE_NOT_FOUND;
}

fn void c3array_remove_all(C3Array* a) @export("c3array_remove_all")
{
    if (!a) return;
    a.items.clear();
}

fn void c3array_remove_all_free(C3Array* a) @export("c3array_remove_all_free")
{
    if (!a) return;
    for (usz i = 0; i < (usz)a.items.size; i++) a.fm(a.items.get((sz)i));
    a.items.clear();
}

fn CInt c3array_get_at(C3Array* a, usz idx, void** out) @export("c3array_get_at")
{
    if (!a) return CC_ERR_ALLOC;
    if (!out) return CC_ERR_OUT_OF_RANGE;
    if (idx >= (usz)a.items.size) return CC_ERR_OUT_OF_RANGE;
    *out = a.items.get((sz)idx);
    return CC_OK;
}

fn CInt c3array_get_last(C3Array* a, void** out) @export("c3array_get_last")
{
    if (!a) return CC_ERR_ALLOC;
    if (!out) return CC_ERR_OUT_OF_RANGE;
    if (a.items.size == 0) return CC_ERR_OUT_OF_RANGE;
    *out = a.items.get(a.items.size - 1);
    return CC_OK;
}

fn usz c3array_size(C3Array* a) @export("c3array_size")
{
    return a ? (usz)a.items.size : 0;
}

fn usz c3array_capacity(C3Array* a) @export("c3array_capacity")
{
    return aCapacity(a);
}

fn void** c3array_get_buffer(C3Array* a) @export("c3array_get_buffer")
{
    if (!a) return null;
    return a.items.entries;
}

// ---- copies / ordering ----------------------------------------------------

fn CInt c3array_subarray(C3Array* a, usz from, usz to, C3Array** out) @export("c3array_subarray")
{
    if (!a) return CC_ERR_ALLOC;
    if (from > to || to >= (usz)a.items.size) return CC_ERR_INVALID_RANGE;
    CInt r = aNewLike(a, out);
    if (r != CC_OK) return r;
    C3Array* dst = *out;
    for (usz i = from; i <= to; i++)
    {
        r = c3array_add(dst, a.items.get((sz)i));
        if (r != CC_OK)
        {
            c3array_destroy(dst);
            return r;
        }
    }
    return CC_OK;
}

fn CInt c3array_copy_shallow(C3Array* a, C3Array** out) @export("c3array_copy_shallow")
{
    if (!a) return CC_ERR_ALLOC;
    CInt r = aNewLike(a, out);
    if (r != CC_OK) return r;
    C3Array* dst = *out;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        r = c3array_add(dst, a.items.get((sz)i));
        if (r != CC_OK)
        {
            c3array_destroy(dst);
            return r;
        }
    }
    return CC_OK;
}

fn CInt c3array_copy_deep(C3Array* a, CpFn cp, C3Array** out) @export("c3array_copy_deep")
{
    if (!a) return CC_ERR_ALLOC;
    if (!cp) return c3array_copy_shallow(a, out);
    CInt r = aNewLike(a, out);
    if (r != CC_OK) return r;
    C3Array* dst = *out;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        r = c3array_add(dst, cp(a.items.get((sz)i)));
        if (r != CC_OK)
        {
            c3array_destroy(dst);
            return r;
        }
    }
    return CC_OK;
}

fn void c3array_reverse_(C3Array* a) @export("c3array_reverse_")
{
    if (!a) return;
    a.items.reverse();
}

fn CInt c3array_trim_capacity(C3Array* a) @export("c3array_trim_capacity")
{
    if (!a) return CC_ERR_ALLOC;
    usz n = (usz)a.items.size;
    if (n == (usz)a.items.capacity) return CC_OK;
    if (n == 0)
    {
        alloc::free(a.items.allocator, a.items.entries);
        a.items.entries = null;
        a.items.capacity = 0;
        return CC_OK;
    }
    if (try void* p = alloc::realloc_try(a.items.allocator, a.items.entries,
            (sz)(n * void*::size)))
    {
        a.items.entries = (void**)p;
        a.items.capacity = (sz)n;
        return CC_OK;
    }
    return CC_ERR_ALLOC;
}

// ---- searches / callbacks -------------------------------------------------

fn usz c3array_contains(C3Array* a, void* e) @export("c3array_contains")
{
    if (!a) return 0;
    usz n = 0;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        if (a.items.get((sz)i) == e) n++;
    }
    return n;
}

fn usz c3array_contains_value(C3Array* a, void* e, CompareFn cmp) @export("c3array_contains_value")
{
    if (!a) return 0;
    if (!cmp) return c3array_contains(a, e);
    usz n = 0;
    void* ev = e;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        void* vv = a.items.get((sz)i);
        if (cmp(&ev, &vv) == 0) n++;
    }
    return n;
}

fn CInt c3array_index_of(C3Array* a, void* e, usz* idx) @export("c3array_index_of")
{
    if (!a) return CC_ERR_ALLOC;
    if (!idx) return CC_ERR_VALUE_NOT_FOUND;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        if (a.items.get((sz)i) == e)
        {
            *idx = i;
            return CC_OK;
        }
    }
    return CC_ERR_VALUE_NOT_FOUND;
}

CompareFn gSortCmp;

fn int sortWrap(void* pa, void* pb) @private
{
    void* av = *(void**)pa;
    void* bv = *(void**)pb;
    return gSortCmp(&av, &bv);
}

fn void c3array_sort(C3Array* a, CompareFn cmp) @export("c3array_sort")
{
    if (!a || !cmp) return;
    gSortCmp = cmp;
    c3_qsort(a.items.entries, (usz)a.items.size, void*::size, &sortWrap);
}

fn void c3array_map(C3Array* a, MapFn fnc) @export("c3array_map")
{
    if (!a || !fnc) return;
    for (usz i = 0; i < (usz)a.items.size; i++) fnc(a.items.get((sz)i));
}

fn void c3array_reduce(C3Array* a, ReduceFn fnc, void* result) @export("c3array_reduce")
{
    if (!a || !fnc) return;
    usz n = (usz)a.items.size;
    if (n == 0) return;
    if (n == 1)
    {
        fnc(a.items.get(0), null, result);
        return;
    }
    fnc(a.items.get(0), a.items.get(1), result);
    for (usz i = 2; i < n; i++) fnc(result, a.items.get((sz)i), result);
}

fn CInt c3array_filter_mut(C3Array* a, PredFn pred) @export("c3array_filter_mut")
{
    if (!a) return CC_ERR_ALLOC;
    if (!pred) return CC_OK;
    usz w = 0;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        void* e = a.items.get((sz)i);
        if (pred(&e))
        {
            a.items.set((sz)w, e);
            w++;
        }
    }
    a.items.size = (sz)w;
    return CC_OK;
}

fn CInt c3array_filter(C3Array* a, PredFn pred, C3Array** out) @export("c3array_filter")
{
    if (!a) return CC_ERR_ALLOC;
    if (!pred) return c3array_copy_shallow(a, out);
    CInt r = aNewLike(a, out);
    if (r != CC_OK) return r;
    C3Array* dst = *out;
    for (usz i = 0; i < (usz)a.items.size; i++)
    {
        void* e = a.items.get((sz)i);
        if (!pred(&e)) continue;
        r = c3array_add(dst, e);
        if (r != CC_OK)
        {
            c3array_destroy(dst);
            return r;
        }
    }
    return CC_OK;
}

// ---- iterators ------------------------------------------------------------

fn void c3array_iter_init(ArrayIter* iter, C3Array* a) @export("c3array_iter_init")
{
    if (!iter) return;
    iter.ar = a;
    iter.index = 0;
    iter.last_removed = false;
}

fn CInt c3array_iter_next(ArrayIter* iter, void** out) @export("c3array_iter_next")
{
    if (!iter) return CC_ITER_END;
    C3Array* a = aOf(iter.ar);
    if (iter.index >= (usz)a.items.size) return CC_ITER_END;
    if (out) *out = a.items.get((sz)iter.index);
    iter.index++;
    iter.last_removed = false;
    return CC_OK;
}

fn CInt c3array_iter_remove(ArrayIter* iter, void** out) @export("c3array_iter_remove")
{
    if (!iter) return CC_ERR_OUT_OF_RANGE;
    if (iter.last_removed) return CC_ERR_VALUE_NOT_FOUND;
    if (iter.index == 0) return CC_ERR_OUT_OF_RANGE;
    CInt r = aRemoveAt(aOf(iter.ar), iter.index - 1, out);
    if (r == CC_OK) iter.last_removed = true;
    return r;
}

fn CInt c3array_iter_add(ArrayIter* iter, void* e) @export("c3array_iter_add")
{
    if (!iter) return CC_ERR_OUT_OF_RANGE;
    CInt r = c3array_add_at(aOf(iter.ar), e, iter.index);
    if (r == CC_OK) iter.index++;
    return r;
}

fn CInt c3array_iter_replace(ArrayIter* iter, void* e, void** out) @export("c3array_iter_replace")
{
    if (!iter) return CC_ERR_OUT_OF_RANGE;
    if (iter.index == 0) return CC_ERR_OUT_OF_RANGE;
    return c3array_replace_at(aOf(iter.ar), e, iter.index - 1, out);
}

fn usz c3array_iter_index(ArrayIter* iter) @export("c3array_iter_index")
{
    return iter ? iter.index - 1 : 0;
}

fn void c3array_zip_iter_init(ArrayZipIter* iter, C3Array* a1, C3Array* a2) @export("c3array_zip_iter_init")
{
    if (!iter) return;
    iter.ar1 = a1;
    iter.ar2 = a2;
    iter.index = 0;
    iter.last_removed = false;
}

fn CInt c3array_zip_iter_next(ArrayZipIter* iter, void** o1, void** o2) @export("c3array_zip_iter_next")
{
    if (!iter) return CC_ITER_END;
    C3Array* a1 = aOf(iter.ar1);
    C3Array* a2 = aOf(iter.ar2);
    if (iter.index >= (usz)a1.items.size || iter.index >= (usz)a2.items.size) return CC_ITER_END;
    if (o1) *o1 = a1.items.get((sz)iter.index);
    if (o2) *o2 = a2.items.get((sz)iter.index);
    iter.index++;
    iter.last_removed = false;
    return CC_OK;
}

fn CInt c3array_zip_iter_add(ArrayZipIter* iter, void* e1, void* e2) @export("c3array_zip_iter_add")
{
    if (!iter) return CC_ERR_OUT_OF_RANGE;
    CInt r = c3array_add_at(aOf(iter.ar1), e1, iter.index);
    if (r != CC_OK) return r;
    r = c3array_add_at(aOf(iter.ar2), e2, iter.index);
    if (r != CC_OK) return r;
    iter.index++;
    return CC_OK;
}

fn CInt c3array_zip_iter_remove(ArrayZipIter* iter, void** o1, void** o2) @export("c3array_zip_iter_remove")
{
    if (!iter) return CC_ERR_OUT_OF_RANGE;
    if (iter.index == 0) return CC_ERR_OUT_OF_RANGE;
    if (iter.last_removed) return CC_ERR_VALUE_NOT_FOUND;
    C3Array* a1 = aOf(iter.ar1);
    C3Array* a2 = aOf(iter.ar2);
    usz i = iter.index - 1;
    if (i >= (usz)a1.items.size || i >= (usz)a2.items.size) return CC_ERR_OUT_OF_RANGE;
    CInt r1 = aRemoveAt(a1, i, o1);
    CInt r2 = aRemoveAt(a2, i, o2);
    if (r1 == CC_OK && r2 == CC_OK)
    {
        iter.last_removed = true;
        return CC_OK;
    }
    return r1 != CC_OK ? r1 : r2;
}

fn CInt c3array_zip_iter_replace(ArrayZipIter* iter, void* e1, void* e2, void** o1, void** o2) @export("c3array_zip_iter_replace")
{
    if (!iter) return CC_ERR_OUT_OF_RANGE;
    if (iter.index == 0) return CC_ERR_OUT_OF_RANGE;
    usz i = iter.index - 1;
    CInt r1 = c3array_replace_at(aOf(iter.ar1), e1, i, o1);
    CInt r2 = c3array_replace_at(aOf(iter.ar2), e2, i, o2);
    return r1 != CC_OK ? r1 : r2;
}

fn usz c3array_zip_iter_index(ArrayZipIter* iter) @export("c3array_zip_iter_index")
{
    return iter ? iter.index - 1 : 0;
}
