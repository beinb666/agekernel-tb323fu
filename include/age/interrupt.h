#ifndef AGE_INTERRUPT_H
#define AGE_INTERRUPT_H

#include "age/platform.h"

struct age_interrupt_controller {
    uintptr_t distributor;
    uintptr_t redistributor;
    uintptr_t sgi;
    uint64_t counter_frequency;
    uint32_t timer_intid;
    bool initialized;
    uint64_t spurious_interrupts;
    uint64_t unexpected_interrupts;
    uint64_t deferred_timer_interrupts;
};

age_status_t age_interrupt_init(
    struct age_interrupt_controller *controller,
    const struct age_platform_info *platform,
    uint64_t resident_mpidr);
age_status_t age_timer_arm_deadline(
    struct age_interrupt_controller *controller,
    uint64_t deadline_ns);
void age_timer_disarm(struct age_interrupt_controller *controller);
uint32_t age_interrupt_ack(
    struct age_interrupt_controller *controller);
void age_interrupt_complete(
    struct age_interrupt_controller *controller,
    uint32_t interrupt_id);
bool age_interrupt_mask_local(
    struct age_interrupt_controller *controller,
    uint32_t interrupt_id);

#endif
