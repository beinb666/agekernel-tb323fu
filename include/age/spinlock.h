#ifndef AGE_SPINLOCK_H
#define AGE_SPINLOCK_H

#include "age/types.h"

#define AGE_LOCK_SPIN_LIMIT 1000000U

static inline bool age_bounded_lock_acquire(uint8_t *lock,
                                               uint32_t spin_limit)
{
    uint32_t spins;

    if (!lock || !spin_limit)
        return false;
    for (spins = 0; spins < spin_limit; ++spins) {
        if (!__atomic_test_and_set(lock, __ATOMIC_ACQUIRE))
            return true;
#if defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    return false;
}

static inline void age_bounded_lock_release(uint8_t *lock)
{
    __atomic_clear(lock, __ATOMIC_RELEASE);
}

#endif
