#ifndef AGE_ARENA_H
#define AGE_ARENA_H

#include "age/types.h"

struct age_arena_block;

struct age_arena {
    uintptr_t base;
    size_t size;
    size_t allocated;
    size_t peak_allocated;
    struct age_arena_block *head;
    uint8_t lock;
    uint64_t allocation_failures;
    uint64_t invalid_frees;
    uint64_t corruption_events;
    uint64_t lock_timeouts;
};

struct age_arena_stats {
    size_t size;
    size_t allocated;
    size_t peak_allocated;
    size_t available;
    uint64_t allocation_failures;
    uint64_t invalid_frees;
    uint64_t corruption_events;
    uint64_t lock_timeouts;
};

age_status_t age_arena_init(struct age_arena *arena,
                                void *base,
                                size_t size);
void *age_arena_alloc(struct age_arena *arena,
                        size_t size,
                        size_t alignment);
age_status_t age_arena_free(struct age_arena *arena, void *address);
bool age_arena_owns(const struct age_arena *arena, const void *address);
size_t age_arena_available(struct age_arena *arena);
age_status_t age_arena_validate(struct age_arena *arena);
age_status_t age_arena_get_stats(struct age_arena *arena,
                                     struct age_arena_stats *stats);

#endif
