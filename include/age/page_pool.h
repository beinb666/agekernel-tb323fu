#ifndef AGE_PAGE_POOL_H
#define AGE_PAGE_POOL_H

#include "age/types.h"

#define AGE_PAGE_SIZE 4096U
#define AGE_PAGE_POOL_MAX_PAGES 8192U

struct age_page_pool {
    uintptr_t base;
    size_t size;
    uint32_t page_count;
    uint32_t allocated_pages;
    uint8_t lock;
    uint64_t allocation_failures;
    uint64_t invalid_frees;
    uint64_t corruption_events;
    uint64_t lock_timeouts;
    uint8_t bitmap[AGE_PAGE_POOL_MAX_PAGES / 8U];
};

struct age_page_pool_stats {
    size_t size;
    size_t allocated;
    size_t available;
    uint64_t allocation_failures;
    uint64_t invalid_frees;
    uint64_t corruption_events;
    uint64_t lock_timeouts;
};

age_status_t age_page_pool_init(struct age_page_pool *pool,
                                    void *base,
                                    size_t size);
void *age_page_pool_alloc(struct age_page_pool *pool, size_t size);
age_status_t age_page_pool_free(struct age_page_pool *pool,
                                    void *address,
                                    size_t size);
bool age_page_pool_owns(const struct age_page_pool *pool,
                          const void *address);
size_t age_page_pool_available(struct age_page_pool *pool);
age_status_t age_page_pool_get_stats(
    struct age_page_pool *pool,
    struct age_page_pool_stats *stats);

#endif
