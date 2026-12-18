/*
 * Atomic operations for ARMv4T (no LDREX/STREX), as called by clang for
 * __atomic_* / __sync_* builtins (SDL and other modern C code use them).
 *
 * The N-Gage is single-core.  Aligned word loads/stores are atomic, SWP is an
 * atomic exchange.  Read-modify-write operations take a global lock built on
 * SWP; a thread that cannot get the lock sleeps for a tick instead of
 * spinning, so a higher-priority thread never starves the lock holder.
 */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;

extern void User_AfterHighRes(int us) __asm__("_ZN4User5AfterE27TTimeIntervalMicroSeconds32");

static volatile u32 ngage_atomic_lock;

static inline u32 swp(volatile u32 *p, u32 v)
{
    u32 old;
    __asm__ __volatile__("swp %0, %2, [%1]" : "=&r"(old) : "r"(p), "r"(v) : "memory");
    return old;
}

static void lock(void)
{
    int spins = 0;
    while (swp(&ngage_atomic_lock, 1)) {
        if (++spins > 16) {
            User_AfterHighRes(1); /* yield to the lock holder */
            spins = 0;
        }
    }
}

static inline void unlock(void)
{
    __asm__ __volatile__("" ::: "memory");
    ngage_atomic_lock = 0;
}

#define W __attribute__((weak))

W void ngage_sync_synchronize(void) __asm__("__sync_synchronize");
W void ngage_sync_synchronize(void) { __asm__ __volatile__("" ::: "memory"); }

/* ---- 4-byte -------------------------------------------------------------- */
W u32 ngage_atomic_load_4(const volatile void *p, int m) __asm__("__atomic_load_4");
W u32 ngage_atomic_load_4(const volatile void *p, int m) { (void)m; return *(const volatile u32 *)p; }
W void ngage_atomic_store_4(volatile void *p, u32 v, int m) __asm__("__atomic_store_4");
W void ngage_atomic_store_4(volatile void *p, u32 v, int m) { (void)m; *(volatile u32 *)p = v; }
W u32 ngage_atomic_exchange_4(volatile void *p, u32 v, int m) __asm__("__atomic_exchange_4");
W u32 ngage_atomic_exchange_4(volatile void *p, u32 v, int m) { (void)m; return swp((volatile u32 *)p, v); }

W int ngage_atomic_compare_exchange_4(volatile void *p, void *expected, u32 desired, int s, int f) __asm__("__atomic_compare_exchange_4");
W int ngage_atomic_compare_exchange_4(volatile void *p, void *expected, u32 desired, int s, int f)
{
    int ok;
    (void)s; (void)f;
    lock();
    if (*(volatile u32 *)p == *(u32 *)expected) {
        *(volatile u32 *)p = desired;
        ok = 1;
    } else {
        *(u32 *)expected = *(volatile u32 *)p;
        ok = 0;
    }
    unlock();
    return ok;
}

#define RMW(n, T, name, op)                                                    \
    W T ngage_af_##name##_##n(volatile void *p, T v, int m) __asm__("__atomic_fetch_" #name "_" #n); \
    W T ngage_af_##name##_##n(volatile void *p, T v, int m)              \
    {                                                                          \
        T old;                                                                 \
        (void)m;                                                               \
        lock();                                                                \
        old = *(volatile T *)p;                                                \
        *(volatile T *)p = (T)(op);                                            \
        unlock();                                                              \
        return old;                                                            \
    }                                                                          \
    W T ngage_aff_##name##_##n(volatile void *p, T v, int m) __asm__("__atomic_" #name "_fetch_" #n); \
    W T ngage_aff_##name##_##n(volatile void *p, T v, int m)              \
    {                                                                          \
        T old;                                                                 \
        (void)m;                                                               \
        lock();                                                                \
        old = *(volatile T *)p;                                                \
        *(volatile T *)p = (T)(op);                                            \
        old = *(volatile T *)p;                                                \
        unlock();                                                              \
        return old;                                                            \
    }                                                                          \
    W T ngage_sf_##name##_##n(volatile void *p, T v) __asm__("__sync_fetch_and_" #name "_" #n); \
    W T ngage_sf_##name##_##n(volatile void *p, T v) { return ngage_af_##name##_##n(p, v, 5); } \
    W T ngage_saf_##name##_##n(volatile void *p, T v) __asm__("__sync_" #name "_and_fetch_" #n); \
    W T ngage_saf_##name##_##n(volatile void *p, T v) { return ngage_aff_##name##_##n(p, v, 5); }

#define RMW_ALL(n, T)                                                          \
    RMW(n, T, add, old + v)                                                    \
    RMW(n, T, sub, old - v)                                                    \
    RMW(n, T, and, old & v)                                                    \
    RMW(n, T, or, old | v)                                                     \
    RMW(n, T, xor, old ^ v)                                                    \
    RMW(n, T, nand, ~(old & v))

RMW_ALL(1, u8)
RMW_ALL(2, u16)
RMW_ALL(4, u32)
RMW_ALL(8, u64)

#define SMALL(n, T)                                                            \
    W T ngage_al_##n(const volatile void *p, int m) __asm__("__atomic_load_" #n); W T ngage_al_##n(const volatile void *p, int m) { (void)m; return *(const volatile T *)p; } \
    W void ngage_as_##n(volatile void *p, T v, int m) __asm__("__atomic_store_" #n); W void ngage_as_##n(volatile void *p, T v, int m) { (void)m; *(volatile T *)p = v; } \
    W T ngage_ax_##n(volatile void *p, T v, int m) __asm__("__atomic_exchange_" #n); \
    W T ngage_ax_##n(volatile void *p, T v, int m)                    \
    {                                                                          \
        T old;                                                                 \
        (void)m;                                                               \
        lock();                                                                \
        old = *(volatile T *)p;                                                \
        *(volatile T *)p = v;                                                  \
        unlock();                                                              \
        return old;                                                            \
    }                                                                          \
    W int ngage_acx_##n(volatile void *p, void *e, T d, int s, int f) __asm__("__atomic_compare_exchange_" #n); \
    W int ngage_acx_##n(volatile void *p, void *e, T d, int s, int f) \
    {                                                                          \
        int ok;                                                                \
        (void)s; (void)f;                                                      \
        lock();                                                                \
        if (*(volatile T *)p == *(T *)e) {                                     \
            *(volatile T *)p = d;                                              \
            ok = 1;                                                            \
        } else {                                                               \
            *(T *)e = *(volatile T *)p;                                        \
            ok = 0;                                                            \
        }                                                                      \
        unlock();                                                              \
        return ok;                                                             \
    }

SMALL(1, u8)
SMALL(2, u16)

/* 8-byte load/store are not single instructions on ARMv4 */
W u64 ngage_atomic_load_8(const volatile void *p, int m) __asm__("__atomic_load_8");
W u64 ngage_atomic_load_8(const volatile void *p, int m)
{
    u64 v;
    (void)m;
    lock();
    v = *(const volatile u64 *)p;
    unlock();
    return v;
}
W void ngage_atomic_store_8(volatile void *p, u64 v, int m) __asm__("__atomic_store_8");
W void ngage_atomic_store_8(volatile void *p, u64 v, int m)
{
    (void)m;
    lock();
    *(volatile u64 *)p = v;
    unlock();
}
W u64 ngage_atomic_exchange_8(volatile void *p, u64 v, int m) __asm__("__atomic_exchange_8");
W u64 ngage_atomic_exchange_8(volatile void *p, u64 v, int m)
{
    u64 old;
    (void)m;
    lock();
    old = *(volatile u64 *)p;
    *(volatile u64 *)p = v;
    unlock();
    return old;
}
W int ngage_atomic_compare_exchange_8(volatile void *p, void *e, u64 d, int s, int f) __asm__("__atomic_compare_exchange_8");
W int ngage_atomic_compare_exchange_8(volatile void *p, void *e, u64 d, int s, int f)
{
    int ok;
    (void)s; (void)f;
    lock();
    if (*(volatile u64 *)p == *(u64 *)e) {
        *(volatile u64 *)p = d;
        ok = 1;
    } else {
        *(u64 *)e = *(volatile u64 *)p;
        ok = 0;
    }
    unlock();
    return ok;
}

/* __sync compare-and-swap / lock helpers */
W u32 ngage_sync_val_compare_and_swap_4(volatile void *p, u32 o, u32 n) __asm__("__sync_val_compare_and_swap_4");
W u32 ngage_sync_val_compare_and_swap_4(volatile void *p, u32 o, u32 n)
{
    u32 cur;
    lock();
    cur = *(volatile u32 *)p;
    if (cur == o)
        *(volatile u32 *)p = n;
    unlock();
    return cur;
}
W int ngage_sync_bool_compare_and_swap_4(volatile void *p, u32 o, u32 n) __asm__("__sync_bool_compare_and_swap_4");
W int ngage_sync_bool_compare_and_swap_4(volatile void *p, u32 o, u32 n) { return ngage_sync_val_compare_and_swap_4(p, o, n) == o; }
W u32 ngage_sync_lock_test_and_set_4(volatile void *p, u32 v) __asm__("__sync_lock_test_and_set_4");
W u32 ngage_sync_lock_test_and_set_4(volatile void *p, u32 v) { return swp((volatile u32 *)p, v); }
W void ngage_sync_lock_release_4(volatile void *p) __asm__("__sync_lock_release_4");
W void ngage_sync_lock_release_4(volatile void *p) { *(volatile u32 *)p = 0; }
W int ngage_atomic_is_lock_free(unsigned size, const volatile void *p) __asm__("__atomic_is_lock_free");
W int ngage_atomic_is_lock_free(unsigned size, const volatile void *p) { (void)p; return size == 4; }
