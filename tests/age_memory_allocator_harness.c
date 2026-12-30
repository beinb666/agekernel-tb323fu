#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "age/arena.h"
#include "age/page_pool.h"

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,        \
                    __LINE__, #expression);                                  \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static int test_arena(void)
{
    struct age_arena arena;
    struct age_arena_stats stats;
    unsigned char *storage = aligned_alloc(16U, 64U * 1024U);
    unsigned char *first;
    unsigned char *second;
    unsigned char *corrupt;

    CHECK(storage != NULL);
    CHECK(age_arena_init(&arena, storage, 64U * 1024U) == AGE_OK);
    first = age_arena_alloc(&arena, 37U, 1U << 5);
    second = age_arena_alloc(&arena, 409U, 64U);
    CHECK(first != NULL && second != NULL);
    for (size_t index = 0; index < 37U; ++index)
        CHECK(first[index] == 0);
    CHECK(((uintptr_t)first & 31U) == 0);
    CHECK(age_arena_owns(&arena, first));
    CHECK(age_arena_get_stats(&arena, &stats) == AGE_OK);
    CHECK(stats.allocated > 0 && stats.available > 0);
    memset(first, 0xa5, 37U);
    CHECK(age_arena_free(&arena, first) == AGE_OK);
    CHECK(age_arena_free(&arena, first) == AGE_EINVAL);
    CHECK(age_arena_free(&arena, second) == AGE_OK);
    CHECK(age_arena_validate(&arena) == AGE_OK);

    corrupt = age_arena_alloc(&arena, 24U, 16U);
    CHECK(corrupt != NULL);
    corrupt[24U] ^= 0x01U;
    CHECK(age_arena_free(&arena, corrupt) == AGE_ECORRUPT);
    free(storage);
    return 0;
}

static int test_page_pool(void)
{
    struct age_page_pool pool;
    struct age_page_pool_stats stats;
    unsigned char *storage = aligned_alloc(AGE_PAGE_SIZE, 16U * AGE_PAGE_SIZE);
    unsigned char *pages;

    CHECK(storage != NULL);
    CHECK(age_page_pool_init(&pool, storage, 16U * AGE_PAGE_SIZE) == AGE_OK);
    pages = age_page_pool_alloc(&pool, 2U * AGE_PAGE_SIZE);
    CHECK(pages != NULL && pages == storage);
    for (size_t index = 0; index < 2U * AGE_PAGE_SIZE; ++index)
        CHECK(pages[index] == 0);
    CHECK(age_page_pool_owns(&pool, pages));
    CHECK(age_page_pool_free(&pool, pages, 2U * AGE_PAGE_SIZE) == AGE_OK);
    CHECK(age_page_pool_free(&pool, pages, 2U * AGE_PAGE_SIZE) == AGE_EINVAL);
    CHECK(age_page_pool_get_stats(&pool, &stats) == AGE_OK);
    CHECK(stats.allocated == 0 && stats.available == stats.size);
    free(storage);
    return 0;
}

int main(void)
{
    CHECK(test_arena() == 0);
    CHECK(test_page_pool() == 0);
    printf("age Rust allocator harness: OK\n");
    return 0;
}
