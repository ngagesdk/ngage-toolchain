/*
 * Minimal C++ ABI support for clang-compiled code on EKA1.
 *
 * Memory comes from the thread heap through EUSER (User::Alloc/User::Free),
 * exactly like the SDK's own operator new.  Exceptions and RTTI are not
 * supported (the SDK uses leave/trap instead).
 *
 * Written in C with asm labels so the runtime does not depend on SDK headers.
 */
typedef unsigned int size_t;

extern void *User_Alloc(int size) __asm__("Alloc__4Useri");
extern void User_Free(void *p) __asm__("Free__4UserPv");
extern void User_Invariant(void) __asm__("Invariant__4User");

#define WEAK __attribute__((weak))

/* operator new / delete (Itanium names) */
WEAK void *op_new(size_t n) __asm__("_Znwj");
WEAK void *op_new_arr(size_t n) __asm__("_Znaj");
WEAK void *op_new_nt(size_t n, const void *nt) __asm__("_ZnwjRKSt9nothrow_t");
WEAK void *op_new_arr_nt(size_t n, const void *nt) __asm__("_ZnajRKSt9nothrow_t");
WEAK void op_delete(void *p) __asm__("_ZdlPv");
WEAK void op_delete_arr(void *p) __asm__("_ZdaPv");
WEAK void op_delete_sz(void *p, size_t n) __asm__("_ZdlPvj");
WEAK void op_delete_arr_sz(void *p, size_t n) __asm__("_ZdaPvj");

void *op_new(size_t n) { return User_Alloc((int)(n ? n : 1)); }
void *op_new_arr(size_t n) { return User_Alloc((int)(n ? n : 1)); }
void *op_new_nt(size_t n, const void *nt) { (void)nt; return User_Alloc((int)(n ? n : 1)); }
void *op_new_arr_nt(size_t n, const void *nt) { (void)nt; return User_Alloc((int)(n ? n : 1)); }
void op_delete(void *p) { if (p) User_Free(p); }
void op_delete_arr(void *p) { if (p) User_Free(p); }
void op_delete_sz(void *p, size_t n) { (void)n; if (p) User_Free(p); }
void op_delete_arr_sz(void *p, size_t n) { (void)n; if (p) User_Free(p); }

/* pure virtual / deleted virtual calls */
WEAK void __cxa_pure_virtual(void) { User_Invariant(); }
WEAK void __cxa_deleted_virtual(void) { User_Invariant(); }

/* function-local statics: single-threaded guard (one byte flag) */
WEAK int __cxa_guard_acquire(int *g) { return !*(char *)g; }
WEAK void __cxa_guard_release(int *g) { *(char *)g = 1; }
WEAK void __cxa_guard_abort(int *g) { (void)g; }

/* atexit / static destructors */
#define NGAGE_ATEXIT_MAX 64
static struct { void (*fn)(void *); void *arg; } atexit_tab[NGAGE_ATEXIT_MAX];
static int atexit_n;
void *__dso_handle WEAK = &__dso_handle;

WEAK int __cxa_atexit(void (*fn)(void *), void *arg, void *dso)
{
    (void)dso;
    if (atexit_n >= NGAGE_ATEXIT_MAX)
        return -1;
    atexit_tab[atexit_n].fn = fn;
    atexit_tab[atexit_n].arg = arg;
    atexit_n++;
    return 0;
}

WEAK int __aeabi_atexit(void *arg, void (*fn)(void *), void *dso) { return __cxa_atexit(fn, arg, dso); }

static void call_plain(void *f) { ((void (*)(void))f)(); }
WEAK int atexit(void (*fn)(void)) { return __cxa_atexit(call_plain, (void *)fn, 0); }

void __ngage_run_atexit(void)
{
    while (atexit_n > 0) {
        --atexit_n;
        atexit_tab[atexit_n].fn(atexit_tab[atexit_n].arg);
    }
}

/* EH personality stubs: referenced by objects built without -fno-exceptions */
WEAK void __aeabi_unwind_cpp_pr0(void) { User_Invariant(); }
WEAK void __aeabi_unwind_cpp_pr1(void) { User_Invariant(); }
WEAK void __aeabi_unwind_cpp_pr2(void) { User_Invariant(); }
