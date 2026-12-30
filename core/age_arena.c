#include "age/arena.h"
#include "age/spinlock.h"

#define AGE_ARENA_BLOCK_MAGIC 0x42454741U
#define AGE_ARENA_ALLOCATION_MAGIC 0x41454741U
#define AGE_ARENA_ALLOCATION_FREED 0x46454741U
#define AGE_ARENA_GRANULE 16U
#define AGE_ARENA_CANARY 0x9e3779b97f4a7c15ULL

struct age_arena_block {
    uint32_t magic;
    uint32_t free;
    size_t size;
    struct age_arena_block *previous;
    struct age_arena_block *next;
};

struct age_arena_allocation {
    uint32_t magic;
    uint32_t state;
    struct age_arena_block *block;
    size_t requested_size;
    uint64_t canary;
};

static bool age_arena_power_of_two(size_t value)
{
    return value && !(value & (value - 1U));
}

static bool age_arena_align_up(uintptr_t value,
                                 size_t alignment,
                                 uintptr_t *result)
{
    uintptr_t mask;

    if (!result || !age_arena_power_of_two(alignment))
        return false;
    mask = alignment - 1U;
    if (value > UINTPTR_MAX - mask)
        return false;
    *result = (value + mask) & ~mask;
    return true;
}

static bool age_arena_lock(struct age_arena *arena)
{
    if (!age_bounded_lock_acquire(&arena->lock, AGE_LOCK_SPIN_LIMIT)) {
        __atomic_fetch_add(&arena->lock_timeouts, 1U, __ATOMIC_RELAXED);
        return false;
    }
    return true;
}

static void age_arena_unlock(struct age_arena *arena)
{
    age_bounded_lock_release(&arena->lock);
}

static void age_arena_zero(void *address, size_t size)
{
    uint8_t *bytes = address;

    while (size--)
        *bytes++ = 0;
}

static void age_arena_store_u64(void *address, uint64_t value)
{
    uint8_t *bytes = address;
    uint32_t index;

    for (index = 0; index < sizeof(value); ++index)
        bytes[index] = (uint8_t)(value >> (index * 8U));
}

static uint64_t age_arena_load_u64(const void *address)
{
    const uint8_t *bytes = address;
    uint64_t value = 0;
    uint32_t index;

    for (index = 0; index < sizeof(value); ++index)
        value |= (uint64_t)bytes[index] << (index * 8U);
    return value;
}

static uint64_t age_arena_canary(
    const struct age_arena_allocation *allocation,
    const void *payload)
{
    return AGE_ARENA_CANARY ^ (uint64_t)(uintptr_t)allocation->block ^
           (uint64_t)(uintptr_t)payload ^ (uint64_t)allocation->requested_size;
}

static bool age_arena_range(const struct age_arena *arena,
                              uintptr_t address,
                              size_t size)
{
    uintptr_t end;

    if (!arena || address < arena->base || size > arena->size)
        return false;
    end = arena->base + arena->size;
    return address <= end - size;
}

age_status_t age_arena_init(struct age_arena *arena,
                                void *base,
                                size_t size)
{
    uintptr_t aligned_base;
    uintptr_t end;
    struct age_arena_block *block;

    if (!arena || !base || size <= sizeof(*block) ||
        !age_arena_align_up((uintptr_t)base, AGE_ARENA_GRANULE,
                              &aligned_base) ||
        (uintptr_t)base > UINTPTR_MAX - size)
        return AGE_EINVAL;
    end = (uintptr_t)base + size;
    end &= ~((uintptr_t)AGE_ARENA_GRANULE - 1U);
    if (end <= aligned_base + sizeof(*block))
        return AGE_EINVAL;
    age_arena_zero(arena, sizeof(*arena));
    arena->base = aligned_base;
    arena->size = end - aligned_base;
    block = (struct age_arena_block *)aligned_base;
    age_arena_zero(block, sizeof(*block));
    block->magic = AGE_ARENA_BLOCK_MAGIC;
    block->free = 1;
    block->size = arena->size;
    arena->head = block;
    return AGE_OK;
}

static size_t age_arena_block_available(
    const struct age_arena_block *block)
{
    size_t overhead = sizeof(*block) +
                      sizeof(struct age_arena_allocation) +
                      sizeof(uint64_t);

    return block->size > overhead ? block->size - overhead : 0;
}

static bool age_arena_validate_locked(struct age_arena *arena,
                                        size_t *available_out)
{
    struct age_arena_block *block;
    struct age_arena_block *previous = NULL;
    uintptr_t cursor;
    uintptr_t end;
    size_t available = 0;
    size_t maximum_blocks;
    size_t visited = 0;
    size_t allocated = 0;

    if (!arena || !arena->head || arena->base > UINTPTR_MAX - arena->size)
        return false;
    cursor = arena->base;
    end = arena->base + arena->size;
    maximum_blocks = arena->size / sizeof(struct age_arena_block) + 1U;
    for (block = arena->head; block; block = block->next) {
        uintptr_t block_end;

        if (++visited > maximum_blocks || (uintptr_t)block != cursor ||
            !age_arena_range(arena, (uintptr_t)block, sizeof(*block)) ||
            block->magic != AGE_ARENA_BLOCK_MAGIC ||
            block->previous != previous ||
            block->free > 1U ||
            block->size < sizeof(*block) ||
            (block->size & (AGE_ARENA_GRANULE - 1U)) ||
            block->size > end - cursor)
            return false;
        block_end = cursor + block->size;
        if (block->next && (uintptr_t)block->next != block_end)
            return false;
        if (block->free)
            available += age_arena_block_available(block);
        else
            allocated += block->size;
        previous = block;
        cursor = block_end;
    }
    if (cursor != end || allocated != arena->allocated)
        return false;
    if (available_out)
        *available_out = available;
    return true;
}

static void age_arena_split(struct age_arena_block *block,
                              size_t consumed)
{
    struct age_arena_block *tail;
    size_t remaining = block->size - consumed;

    if (remaining < sizeof(*tail) + sizeof(struct age_arena_allocation) +
                        sizeof(uint64_t) + AGE_ARENA_GRANULE)
        return;
    tail = (struct age_arena_block *)((uint8_t *)block + consumed);
    age_arena_zero(tail, sizeof(*tail));
    tail->magic = AGE_ARENA_BLOCK_MAGIC;
    tail->free = 1;
    tail->size = remaining;
    tail->previous = block;
    tail->next = block->next;
    if (tail->next)
        tail->next->previous = tail;
    block->next = tail;
    block->size = consumed;
}

void *age_arena_alloc(struct age_arena *arena,
                        size_t size,
                        size_t alignment)
{
    struct age_arena_block *block;

    if (!arena || !size || !age_arena_power_of_two(alignment))
        return NULL;
    if (alignment < AGE_ARENA_GRANULE)
        alignment = AGE_ARENA_GRANULE;
    if (!age_arena_lock(arena)) {
        __atomic_fetch_add(&arena->allocation_failures, 1U, __ATOMIC_RELAXED);
        return NULL;
    }
    if (!age_arena_validate_locked(arena, NULL)) {
        __atomic_fetch_add(&arena->corruption_events, 1U, __ATOMIC_RELAXED);
        __atomic_fetch_add(&arena->allocation_failures, 1U, __ATOMIC_RELAXED);
        age_arena_unlock(arena);
        return NULL;
    }
    for (block = arena->head; block; block = block->next) {
        struct age_arena_allocation *allocation;
        uintptr_t payload;
        uintptr_t end;
        uintptr_t consumed_end;
        size_t consumed;

        if (block->magic != AGE_ARENA_BLOCK_MAGIC || !block->free)
            continue;
        if (!age_arena_align_up(
                (uintptr_t)block + sizeof(*block) + sizeof(*allocation),
                alignment, &payload) ||
            payload > UINTPTR_MAX - size ||
            payload + size > UINTPTR_MAX - sizeof(uint64_t))
            continue;
        end = payload + size + sizeof(uint64_t);
        if (end > (uintptr_t)block + block->size ||
            !age_arena_align_up(end, AGE_ARENA_GRANULE, &consumed_end))
            continue;
        consumed = consumed_end - (uintptr_t)block;
        age_arena_split(block, consumed);
        block->free = 0;
        allocation = (struct age_arena_allocation *)payload - 1;
        allocation->magic = AGE_ARENA_ALLOCATION_MAGIC;
        allocation->state = 1U;
        allocation->block = block;
        allocation->requested_size = size;
        allocation->canary = age_arena_canary(allocation, (void *)payload);
        age_arena_store_u64((void *)(payload + size), allocation->canary);
        arena->allocated += block->size;
        if (arena->allocated > arena->peak_allocated)
            arena->peak_allocated = arena->allocated;
        age_arena_zero((void *)payload, size);
        age_arena_unlock(arena);
        return (void *)payload;
    }
    age_arena_unlock(arena);
    __atomic_fetch_add(&arena->allocation_failures, 1U, __ATOMIC_RELAXED);
    return NULL;
}

static void age_arena_merge_next(struct age_arena_block *block)
{
    struct age_arena_block *next = block->next;

    if (!next || !next->free || next->magic != AGE_ARENA_BLOCK_MAGIC)
        return;
    block->size += next->size;
    block->next = next->next;
    if (block->next)
        block->next->previous = block;
    next->magic = 0;
}

age_status_t age_arena_free(struct age_arena *arena, void *address)
{
    struct age_arena_allocation *allocation;
    struct age_arena_block *block;
    uintptr_t payload = (uintptr_t)address;
    uint64_t expected_canary;

    if (!arena)
        return AGE_EINVAL;
    if (!address)
        return AGE_OK;
    if (!age_arena_owns(arena, address) ||
        payload < arena->base + sizeof(*allocation) ||
        !age_arena_range(arena, payload - sizeof(*allocation),
                           sizeof(*allocation))) {
        __atomic_fetch_add(&arena->invalid_frees, 1U, __ATOMIC_RELAXED);
        return AGE_EINVAL;
    }
    allocation = (struct age_arena_allocation *)address - 1;
    if (!age_arena_lock(arena))
        return AGE_ETIMEOUT;
    if (!age_arena_validate_locked(arena, NULL)) {
        __atomic_fetch_add(&arena->corruption_events, 1U, __ATOMIC_RELAXED);
        age_arena_unlock(arena);
        return AGE_ECORRUPT;
    }
    block = allocation->block;
    if (allocation->magic != AGE_ARENA_ALLOCATION_MAGIC ||
        allocation->state != 1U || !block ||
        !age_arena_range(arena, (uintptr_t)block, sizeof(*block)) ||
        block->magic != AGE_ARENA_BLOCK_MAGIC || block->free ||
        payload < (uintptr_t)block + sizeof(*block) + sizeof(*allocation) ||
        allocation->requested_size > arena->size ||
        payload > UINTPTR_MAX - allocation->requested_size ||
        payload + allocation->requested_size > UINTPTR_MAX - sizeof(uint64_t) ||
        payload + allocation->requested_size + sizeof(uint64_t) >
            (uintptr_t)block + block->size) {
        __atomic_fetch_add(&arena->invalid_frees, 1U, __ATOMIC_RELAXED);
        age_arena_unlock(arena);
        return AGE_EINVAL;
    }
    expected_canary = age_arena_canary(allocation, address);
    if (allocation->canary != expected_canary ||
        age_arena_load_u64((const void *)(payload +
                                           allocation->requested_size)) !=
            expected_canary) {
        __atomic_fetch_add(&arena->corruption_events, 1U, __ATOMIC_RELAXED);
        age_arena_unlock(arena);
        return AGE_ECORRUPT;
    }
    age_arena_zero(address, allocation->requested_size);
    allocation->magic = AGE_ARENA_ALLOCATION_FREED;
    allocation->state = 0;
    allocation->canary = 0;
    block->free = 1;
    if (arena->allocated >= block->size)
        arena->allocated -= block->size;
    else
        arena->allocated = 0;
    age_arena_merge_next(block);
    if (block->previous && block->previous->free) {
        block = block->previous;
        age_arena_merge_next(block);
    }
    age_arena_unlock(arena);
    return AGE_OK;
}

bool age_arena_owns(const struct age_arena *arena, const void *address)
{
    uintptr_t value = (uintptr_t)address;

    return arena && address && value >= arena->base &&
           value < arena->base + arena->size;
}

size_t age_arena_available(struct age_arena *arena)
{
    size_t available = 0;

    if (!arena)
        return 0;
    if (!age_arena_lock(arena))
        return 0;
    if (!age_arena_validate_locked(arena, &available)) {
        __atomic_fetch_add(&arena->corruption_events, 1U, __ATOMIC_RELAXED);
        available = 0;
    }
    age_arena_unlock(arena);
    return available;
}

age_status_t age_arena_validate(struct age_arena *arena)
{
    bool valid;

    if (!arena)
        return AGE_EINVAL;
    if (!age_arena_lock(arena))
        return AGE_ETIMEOUT;
    valid = age_arena_validate_locked(arena, NULL);
    if (!valid)
        __atomic_fetch_add(&arena->corruption_events, 1U, __ATOMIC_RELAXED);
    age_arena_unlock(arena);
    return valid ? AGE_OK : AGE_ECORRUPT;
}

age_status_t age_arena_get_stats(struct age_arena *arena,
                                     struct age_arena_stats *stats)
{
    size_t available = 0;

    if (!arena || !stats)
        return AGE_EINVAL;
    if (!age_arena_lock(arena))
        return AGE_ETIMEOUT;
    if (!age_arena_validate_locked(arena, &available)) {
        __atomic_fetch_add(&arena->corruption_events, 1U, __ATOMIC_RELAXED);
        age_arena_unlock(arena);
        return AGE_ECORRUPT;
    }
    stats->size = arena->size;
    stats->allocated = arena->allocated;
    stats->peak_allocated = arena->peak_allocated;
    stats->available = available;
    stats->allocation_failures = __atomic_load_n(
        &arena->allocation_failures, __ATOMIC_RELAXED);
    stats->invalid_frees = __atomic_load_n(&arena->invalid_frees,
                                           __ATOMIC_RELAXED);
    stats->corruption_events = __atomic_load_n(&arena->corruption_events,
                                               __ATOMIC_RELAXED);
    stats->lock_timeouts = __atomic_load_n(&arena->lock_timeouts,
                                           __ATOMIC_RELAXED);
    age_arena_unlock(arena);
    return AGE_OK;
}
