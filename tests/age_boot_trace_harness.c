#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "age/boot_trace.h"

#define CHECK(expression)                                                     \
    do {                                                                      \
        if (!(expression)) {                                                  \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,       \
                    __LINE__, #expression);                                   \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static int test_trace_lifecycle(void)
{
    struct age_boot_trace trace;
    struct age_boot_trace_record *latest;
    uint64_t sequence;

    memset(&trace, 0xa5, sizeof(trace));
    age_boot_trace_begin(&trace);
    CHECK(age_boot_trace_valid(&trace));
    CHECK(trace.generation == 1U);
    CHECK(trace.next_sequence == 1U);

    for (sequence = 1U; sequence <= 90U; ++sequence) {
        age_boot_trace_append(&trace, AGE_BOOT_STAGE_KERNEL_COPIED,
                                AGE_BOOT_ERROR_NONE, sequence * 10U,
                                sequence, sequence + 1U);
    }
    CHECK(trace.next_sequence == 91U);
    CHECK(trace.dropped_records == 6U);
    latest = &trace.records[(90U - 1U) % AGE_BOOT_TRACE_CAPACITY];
    CHECK(latest->sequence == 90U);
    CHECK(latest->generation == 1U);
    CHECK(latest->counter == 900U);
    CHECK(latest->detail0 == 90U);

    age_boot_trace_begin(&trace);
    CHECK(trace.generation == 2U);
    CHECK(trace.next_sequence == 91U);
    age_boot_trace_append(&trace, AGE_BOOT_STAGE_LINUX_HANDOFF,
                            AGE_BOOT_ERROR_NONE, 1000U, 0x1234U, 0x5678U);
    latest = &trace.records[(91U - 1U) % AGE_BOOT_TRACE_CAPACITY];
    CHECK(latest->sequence == 91U);
    CHECK(latest->generation == 2U);
    CHECK(latest->stage == AGE_BOOT_STAGE_LINUX_HANDOFF);
    return 0;
}

static int test_corrupt_trace_reset(void)
{
    struct age_boot_trace trace;

    memset(&trace, 0, sizeof(trace));
    trace.magic = 0xdeadbeefU;
    trace.generation = 99U;
    trace.next_sequence = 123U;
    age_boot_trace_begin(&trace);
    CHECK(age_boot_trace_valid(&trace));
    CHECK(trace.generation == 1U);
    CHECK(trace.next_sequence == 1U);
    CHECK(trace.dropped_records == 0U);
    return 0;
}

int main(void)
{
    if (test_trace_lifecycle() != 0 || test_corrupt_trace_reset() != 0)
        return 1;
    puts("age boot trace harness: OK");
    return 0;
}
