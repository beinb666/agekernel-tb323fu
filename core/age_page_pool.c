#include "age/page_pool.h"
#include "age/spinlock.h"

static bool age_page_pool_lock(struct age_page_pool *pool)
{
    if (!age_bounded_lock_acquire(&pool->lock, AGE_LOCK_SPIN_LIMIT)) {
        __atomic_fetch_add(&pool->lock_timeouts, 1U, __ATOMIC_RELAXED);
        return false;
    }
    return true;
}

static void age_page_pool_unlock(struct age_page_pool *pool)
{
    age_bounded_lock_release(&pool->lock);
}

static void age_page_pool_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static bool age_page_pool_used(const struct age_page_pool *pool,
                                 uint32_t page)
{
    return (pool->bitmap[page / 8U] & (uint8_t)(1U << (page % 8U))) != 0;
}

static void age_page_pool_mark(struct age_page_pool *pool,
                                 uint32_t page,
                                 bool used)
{
    uint8_t mask = (uint8_t)(1U << (page % 8U));

    if (used)
        pool->bitmap[page / 8U] |= mask;
    else
        pool->bitmap[page / 8U] &= (uint8_t)~mask;
}

static bool age_page_pool_validate_locked(const struct age_page_pool *pool)
{
    uint32_t page;
    uint32_t allocated = 0;

    if (!pool || !pool->base || !pool->size || !pool->page_count ||
        pool->page_count > AGE_PAGE_POOL_MAX_PAGES ||
        pool->size != (size_t)pool->page_count * AGE_PAGE_SIZE)
        return false;
    for (page = 0; page < pool->page_count; ++page) {
        if (age_page_pool_used(pool, page))
            ++allocated;
    }
    return allocated == pool->allocated_pages;
}

age_status_t age_page_pool_init(struct age_page_pool *pool,
                                    void *base,
                                    size_t size)
{
    uintptr_t address = (uintptr_t)base;
    size_t page_count;

    if (!pool || !base || (address & (AGE_PAGE_SIZE - 1U)) ||
        (size & (AGE_PAGE_SIZE - 1U)) || address > UINTPTR_MAX - size)
        return AGE_EINVAL;
    page_count = size / AGE_PAGE_SIZE;
    if (!page_count || page_count > AGE_PAGE_POOL_MAX_PAGES)
        return AGE_EINVAL;
    age_page_pool_zero(pool, sizeof(*pool));
    pool->base = address;
    pool->size = size;
    pool->page_count = (uint32_t)page_count;
    return AGE_OK;
}

void *age_page_pool_alloc(struct age_page_pool *pool, size_t size)
{
    uint32_t needed;
    uint32_t start;
    uint32_t page;

    if (!pool || !size || size > pool->size ||
        size > SIZE_MAX - (AGE_PAGE_SIZE - 1U))
        return NULL;
    needed = (uint32_t)((size + AGE_PAGE_SIZE - 1U) / AGE_PAGE_SIZE);
    if (!needed || needed > pool->page_count)
        return NULL;
    if (!age_page_pool_lock(pool)) {
        __atomic_fetch_add(&pool->allocation_failures, 1U,
                           __ATOMIC_RELAXED);
        return NULL;
    }
    if (!age_page_pool_validate_locked(pool)) {
        __atomic_fetch_add(&pool->corruption_events, 1U, __ATOMIC_RELAXED);
        __atomic_fetch_add(&pool->allocation_failures, 1U,
                           __ATOMIC_RELAXED);
        age_page_pool_unlock(pool);
        return NULL;
    }
    for (start = 0; start <= pool->page_count - needed; ++start) {
        for (page = 0; page < needed; ++page) {
            if (age_page_pool_used(pool, start + page))
                break;
        }
        if (page != needed) {
            start += page;
            continue;
        }
        for (page = 0; page < needed; ++page)
            age_page_pool_mark(pool, start + page, true);
        pool->allocated_pages += needed;
        age_page_pool_unlock(pool);
        age_page_pool_zero((void *)(pool->base +
                                      (uintptr_t)start * AGE_PAGE_SIZE),
                             (size_t)needed * AGE_PAGE_SIZE);
        return (void *)(pool->base + (uintptr_t)start * AGE_PAGE_SIZE);
    }
    age_page_pool_unlock(pool);
    __atomic_fetch_add(&pool->allocation_failures, 1U, __ATOMIC_RELAXED);
    return NULL;
}

age_status_t age_page_pool_free(struct age_page_pool *pool,
                                    void *address,
                                    size_t size)
{
    uintptr_t value = (uintptr_t)address;
    uint32_t start;
    uint32_t count;
    uint32_t page;

    if (!pool)
        return AGE_EINVAL;
    if (!address && !size)
        return AGE_OK;
    if (!address || !size || size > pool->size ||
        value < pool->base ||
        value >= pool->base + pool->size ||
        (value & (AGE_PAGE_SIZE - 1U)) ||
        size > SIZE_MAX - (AGE_PAGE_SIZE - 1U)) {
        __atomic_fetch_add(&pool->invalid_frees, 1U, __ATOMIC_RELAXED);
        return AGE_EINVAL;
    }
    count = (uint32_t)((size + AGE_PAGE_SIZE - 1U) / AGE_PAGE_SIZE);
    start = (uint32_t)((value - pool->base) / AGE_PAGE_SIZE);
    if (!count || count > pool->page_count ||
        start > pool->page_count - count) {
        __atomic_fetch_add(&pool->invalid_frees, 1U, __ATOMIC_RELAXED);
        return AGE_EINVAL;
    }
    if (!age_page_pool_lock(pool))
        return AGE_ETIMEOUT;
    if (!age_page_pool_validate_locked(pool)) {
        __atomic_fetch_add(&pool->corruption_events, 1U, __ATOMIC_RELAXED);
        age_page_pool_unlock(pool);
        return AGE_ECORRUPT;
    }
    for (page = 0; page < count; ++page) {
        if (!age_page_pool_used(pool, start + page)) {
            __atomic_fetch_add(&pool->invalid_frees, 1U, __ATOMIC_RELAXED);
            age_page_pool_unlock(pool);
            return AGE_EINVAL;
        }
    }
    age_page_pool_zero(address, (size_t)count * AGE_PAGE_SIZE);
    for (page = 0; page < count; ++page)
        age_page_pool_mark(pool, start + page, false);
    if (pool->allocated_pages >= count)
        pool->allocated_pages -= count;
    else
        pool->allocated_pages = 0;
    age_page_pool_unlock(pool);
    return AGE_OK;
}

bool age_page_pool_owns(const struct age_page_pool *pool,
                          const void *address)
{
    uintptr_t value = (uintptr_t)address;

    return pool && address && value >= pool->base &&
           value < pool->base + pool->size;
}

size_t age_page_pool_available(struct age_page_pool *pool)
{
    uint32_t allocated;

    if (!pool)
        return 0;
    if (!age_page_pool_lock(pool))
        return 0;
    if (!age_page_pool_validate_locked(pool)) {
        __atomic_fetch_add(&pool->corruption_events, 1U, __ATOMIC_RELAXED);
        age_page_pool_unlock(pool);
        return 0;
    }
    allocated = pool->allocated_pages;
    age_page_pool_unlock(pool);
    return (size_t)(pool->page_count - allocated) * AGE_PAGE_SIZE;
}

age_status_t age_page_pool_get_stats(
    struct age_page_pool *pool,
    struct age_page_pool_stats *stats)
{
    uint32_t allocated;

    if (!pool || !stats)
        return AGE_EINVAL;
    if (!age_page_pool_lock(pool))
        return AGE_ETIMEOUT;
    if (!age_page_pool_validate_locked(pool)) {
        __atomic_fetch_add(&pool->corruption_events, 1U, __ATOMIC_RELAXED);
        age_page_pool_unlock(pool);
        return AGE_ECORRUPT;
    }
    allocated = pool->allocated_pages;
    stats->size = pool->size;
    stats->allocated = (size_t)allocated * AGE_PAGE_SIZE;
    stats->available = (size_t)(pool->page_count - allocated) *
                       AGE_PAGE_SIZE;
    stats->allocation_failures = __atomic_load_n(
        &pool->allocation_failures, __ATOMIC_RELAXED);
    stats->invalid_frees = __atomic_load_n(&pool->invalid_frees,
                                           __ATOMIC_RELAXED);
    stats->corruption_events = __atomic_load_n(&pool->corruption_events,
                                               __ATOMIC_RELAXED);
    stats->lock_timeouts = __atomic_load_n(&pool->lock_timeouts,
                                           __ATOMIC_RELAXED);
    age_page_pool_unlock(pool);
    return AGE_OK;
}
