#include "age/interrupt.h"
#include "age/mmu.h"

#define AGE_GICD_PIDR2 0xffe8U
#define AGE_GICD_CTLR 0x0000U
#define AGE_GICR_TYPER 0x0008U
#define AGE_GICR_WAKER 0x0014U
#define AGE_GICR_PIDR2 0xffe8U
#define AGE_GICR_SGI_BASE 0x10000U
#define AGE_GICR_IGROUPR0 0x0080U
#define AGE_GICR_ISENABLER0 0x0100U
#define AGE_GICR_ICENABLER0 0x0180U
#define AGE_GICR_ICPENDR0 0x0280U
#define AGE_GICR_ICACTIVER0 0x0380U
#define AGE_GICR_IPRIORITYR 0x0400U
#define AGE_GICR_ICFGR1 0x0c04U

#define AGE_GICR_TYPER_LAST (1ULL << 4)
#define AGE_GICR_TYPER_VLPIS (1ULL << 1)
#define AGE_GICR_WAKER_PROCESSOR_SLEEP (1U << 1)
#define AGE_GICR_WAKER_CHILDREN_ASLEEP (1U << 2)
#define AGE_GIC_WAKE_SPIN_LIMIT 1000000U
#define AGE_GIC_SPECIAL_INTID 1020U
#define AGE_GICD_CTLR_ARE_NS (1U << 4)
#define AGE_GICD_CTLR_ENABLE_GROUP1A (1U << 1)
#define AGE_GICD_CTLR_ENABLE_GROUP1 (1U << 0)
#define AGE_GICD_CTLR_RWP (1U << 31)
#define AGE_ICC_CTLR_EOIMODE (1ULL << 1)

static uint32_t age_mmio_read32(uintptr_t address)
{
    return *(volatile uint32_t *)address;
}

static uint64_t age_mmio_read64(uintptr_t address)
{
    return *(volatile uint64_t *)address;
}

static void age_mmio_write32(uintptr_t address, uint32_t value)
{
    *(volatile uint32_t *)address = value;
}

static uint32_t age_gic_affinity(uint64_t mpidr)
{
    return (uint32_t)(((mpidr >> 32) & 0xffU) << 24) |
           (uint32_t)(((mpidr >> 16) & 0xffU) << 16) |
           (uint32_t)(((mpidr >> 8) & 0xffU) << 8) |
           (uint32_t)(mpidr & 0xffU);
}

static uintptr_t age_gic_find_redistributor(
    const struct age_platform_info *platform,
    uint64_t resident_mpidr)
{
    uint64_t offset;
    uint32_t affinity = age_gic_affinity(resident_mpidr);

    for (offset = 0; offset <= platform->gicr_size - 0x20000U;) {
        uintptr_t frame = (uintptr_t)(platform->gicr_base + offset);
        uint64_t typer = age_mmio_read64(frame + AGE_GICR_TYPER);
        uint32_t pidr2 = age_mmio_read32(frame + AGE_GICR_PIDR2);
        uint64_t stride = platform->gicr_stride
            ? platform->gicr_stride
            : 0x20000U +
                  ((typer & AGE_GICR_TYPER_VLPIS) ? 0x20000U : 0U);

        if (((pidr2 >> 4) & 0xfU) < 3U)
            return 0;
        if ((uint32_t)(typer >> 32) == affinity)
            return frame;
        if (typer & AGE_GICR_TYPER_LAST)
            break;
        if (!stride || stride > UINT64_MAX - offset)
            break;
        offset += stride;
    }
    return 0;
}

static age_status_t age_gic_wake(uintptr_t redistributor)
{
    uint32_t waker = age_mmio_read32(redistributor + AGE_GICR_WAKER);
    uint32_t spins;

    waker &= ~AGE_GICR_WAKER_PROCESSOR_SLEEP;
    age_mmio_write32(redistributor + AGE_GICR_WAKER, waker);
    __asm__ volatile("dsb sy" : : : "memory");
    for (spins = 0; spins < AGE_GIC_WAKE_SPIN_LIMIT; ++spins) {
        if (!(age_mmio_read32(redistributor + AGE_GICR_WAKER) &
              AGE_GICR_WAKER_CHILDREN_ASLEEP))
            return AGE_OK;
        __asm__ volatile("yield");
    }
    return AGE_ETIMEOUT;
}

static age_status_t age_gic_distributor_wait(uintptr_t distributor)
{
    uint32_t spins;

    __asm__ volatile("dsb sy" : : : "memory");
    for (spins = 0; spins < AGE_GIC_WAKE_SPIN_LIMIT; ++spins) {
        if (!(age_mmio_read32(distributor + AGE_GICD_CTLR) &
              AGE_GICD_CTLR_RWP))
            return AGE_OK;
        __asm__ volatile("yield");
    }
    return AGE_ETIMEOUT;
}

static age_status_t age_gic_distributor_enable(uintptr_t distributor)
{
    const uint32_t enable = AGE_GICD_CTLR_ARE_NS |
                            AGE_GICD_CTLR_ENABLE_GROUP1A |
                            AGE_GICD_CTLR_ENABLE_GROUP1;
    uint32_t control;
    age_status_t status;

    status = age_gic_distributor_wait(distributor);
    if (status != AGE_OK)
        return status;
    control = age_mmio_read32(distributor + AGE_GICD_CTLR);
    if ((control & enable) == enable)
        return AGE_OK;
    if (!(control & AGE_GICD_CTLR_ARE_NS) &&
        (control & (AGE_GICD_CTLR_ENABLE_GROUP1A |
                    AGE_GICD_CTLR_ENABLE_GROUP1))) {
        control &= ~(AGE_GICD_CTLR_ENABLE_GROUP1A |
                     AGE_GICD_CTLR_ENABLE_GROUP1);
        age_mmio_write32(distributor + AGE_GICD_CTLR, control);
        status = age_gic_distributor_wait(distributor);
        if (status != AGE_OK)
            return status;
    }
    age_mmio_write32(distributor + AGE_GICD_CTLR, control | enable);
    status = age_gic_distributor_wait(distributor);
    if (status != AGE_OK)
        return status;
    control = age_mmio_read32(distributor + AGE_GICD_CTLR);
    return (control & enable) == enable ? AGE_OK : AGE_ESTATE;
}

static age_status_t age_gic_cpu_interface(void)
{
    uint64_t control;
    uint64_t sre;

    __asm__ volatile("mrs %0, ICC_SRE_EL1" : "=r"(sre));
    sre |= 1U;
    __asm__ volatile("msr ICC_SRE_EL1, %0\nisb" : : "r"(sre) : "memory");
    __asm__ volatile("mrs %0, ICC_SRE_EL1" : "=r"(sre));
    if (!(sre & 1U))
        return AGE_ENOTSUP;
    __asm__ volatile("msr ICC_CTLR_EL1, %0\nisb"
                     : : "r"(0ULL) : "memory");
    __asm__ volatile("mrs %0, ICC_CTLR_EL1" : "=r"(control));
    if (control & AGE_ICC_CTLR_EOIMODE)
        return AGE_ENOTSUP;
    __asm__ volatile("msr ICC_PMR_EL1, %0" : : "r"(0xffULL) : "memory");
    __asm__ volatile("msr ICC_BPR1_EL1, %0" : : "r"(0ULL) : "memory");
    __asm__ volatile("msr ICC_IGRPEN1_EL1, %0\nisb"
                     : : "r"(1ULL) : "memory");
    return AGE_OK;
}

age_status_t age_interrupt_init(
    struct age_interrupt_controller *controller,
    const struct age_platform_info *platform,
    uint64_t resident_mpidr)
{
    uintptr_t redistributor;
    uintptr_t sgi;
    uint32_t timer_bit;
    uint32_t configuration;
    uint32_t pidr2;
    uint64_t frequency;
    age_status_t status;

    if (!controller || !platform || platform->timer_intid < 16U ||
        platform->timer_intid >= 32U)
        return AGE_EINVAL;
    *controller = (struct age_interrupt_controller){0};
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!frequency || frequency > UINT32_MAX)
        return AGE_ENOTSUP;
    status = age_mmu_map_device(platform->gicd_base,
                                  (size_t)platform->gicd_size);
    if (status != AGE_OK)
        return status;
    status = age_mmu_map_device(platform->gicr_base,
                                  (size_t)platform->gicr_size);
    if (status != AGE_OK)
        return status;
    pidr2 = age_mmio_read32((uintptr_t)platform->gicd_base +
                              AGE_GICD_PIDR2);
    if (((pidr2 >> 4) & 0xfU) < 3U)
        return AGE_ENOTSUP;
    redistributor = age_gic_find_redistributor(platform, resident_mpidr);
    if (!redistributor)
        return AGE_ENOENT;
    status = age_gic_wake(redistributor);
    if (status != AGE_OK)
        return status;
    status = age_gic_distributor_enable(
        (uintptr_t)platform->gicd_base);
    if (status != AGE_OK)
        return status;
    status = age_gic_cpu_interface();
    if (status != AGE_OK)
        return status;
    __asm__ volatile("msr cntp_ctl_el0, %0\nisb"
                     : : "r"(0ULL) : "memory");
    sgi = redistributor + AGE_GICR_SGI_BASE;
    timer_bit = 1U << platform->timer_intid;
    age_mmio_write32(sgi + AGE_GICR_ICENABLER0, 0xffffffffU);
    age_mmio_write32(sgi + AGE_GICR_ICPENDR0, 0xffffffffU);
    age_mmio_write32(sgi + AGE_GICR_ICACTIVER0, 0xffffffffU);
    age_mmio_write32(sgi + AGE_GICR_IGROUPR0, 0xffffffffU);
    *(volatile uint8_t *)(sgi + AGE_GICR_IPRIORITYR +
                          platform->timer_intid) = 0x80U;
    configuration = age_mmio_read32(sgi + AGE_GICR_ICFGR1);
    configuration &= ~(2U << ((platform->timer_intid - 16U) * 2U));
    age_mmio_write32(sgi + AGE_GICR_ICFGR1, configuration);
    age_mmio_write32(sgi + AGE_GICR_ISENABLER0, timer_bit);
    __asm__ volatile("dsb sy\nisb" : : : "memory");
    controller->distributor = (uintptr_t)platform->gicd_base;
    controller->redistributor = redistributor;
    controller->sgi = sgi;
    controller->counter_frequency = frequency;
    controller->timer_intid = platform->timer_intid;
    controller->initialized = true;
    return AGE_OK;
}

static uint64_t age_timer_now_ns(uint64_t counter, uint64_t frequency)
{
    uint64_t seconds = counter / frequency;
    uint64_t remainder = counter % frequency;

    if (seconds > UINT64_MAX / 1000000000ULL)
        return UINT64_MAX;
    seconds *= 1000000000ULL;
    remainder = (remainder * 1000000000ULL) / frequency;
    return remainder > UINT64_MAX - seconds
        ? UINT64_MAX
        : seconds + remainder;
}

age_status_t age_timer_arm_deadline(
    struct age_interrupt_controller *controller,
    uint64_t deadline_ns)
{
    uint64_t counter;
    uint64_t now_ns;
    uint64_t remaining_ns;
    uint64_t seconds;
    uint64_t remainder;
    uint64_t ticks;
    uint64_t deadline_ticks;

    if (!controller || !controller->initialized || !deadline_ns ||
        !controller->counter_frequency)
        return AGE_EINVAL;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(counter));
    now_ns = age_timer_now_ns(counter, controller->counter_frequency);
    remaining_ns = deadline_ns > now_ns ? deadline_ns - now_ns : 0;
    seconds = remaining_ns / 1000000000ULL;
    remainder = remaining_ns % 1000000000ULL;
    if (seconds > UINT64_MAX / controller->counter_frequency) {
        ticks = UINT64_MAX;
    } else {
        ticks = seconds * controller->counter_frequency;
        if (remainder > UINT64_MAX / controller->counter_frequency) {
            ticks = UINT64_MAX;
        } else {
            uint64_t product =
                remainder * controller->counter_frequency;
            uint64_t fractional = product / 1000000000ULL;

            if (product % 1000000000ULL)
                ++fractional;

            ticks = fractional > UINT64_MAX - ticks
                ? UINT64_MAX
                : ticks + fractional;
        }
    }
    if (!ticks)
        ticks = 1U;
    deadline_ticks = ticks > UINT64_MAX - counter
        ? UINT64_MAX
        : counter + ticks;
    __asm__ volatile("msr cntp_cval_el0, %0\n"
                     "msr cntp_ctl_el0, %1\n"
                     "isb"
                     : : "r"(deadline_ticks), "r"(1ULL) : "memory");
    return AGE_OK;
}

void age_timer_disarm(struct age_interrupt_controller *controller)
{
    if (!controller || !controller->initialized)
        return;
    __asm__ volatile("msr cntp_ctl_el0, %0\nisb"
                     : : "r"(0ULL) : "memory");
}

uint32_t age_interrupt_ack(
    struct age_interrupt_controller *controller)
{
    uint64_t acknowledge;

    if (!controller || !controller->initialized)
        return AGE_GIC_SPECIAL_INTID;
    __asm__ volatile("mrs %0, ICC_IAR1_EL1" : "=r"(acknowledge));
    return (uint32_t)acknowledge;
}

void age_interrupt_complete(
    struct age_interrupt_controller *controller,
    uint32_t interrupt_id)
{
    if (!controller || !controller->initialized ||
        (interrupt_id & 0xffffffU) >= AGE_GIC_SPECIAL_INTID)
        return;
    __asm__ volatile("msr ICC_EOIR1_EL1, %0\n"
                     "isb"
                     : : "r"((uint64_t)interrupt_id) : "memory");
}

bool age_interrupt_mask_local(
    struct age_interrupt_controller *controller,
    uint32_t interrupt_id)
{
    if (!controller || !controller->initialized || interrupt_id >= 32U)
        return false;
    age_mmio_write32(controller->sgi + AGE_GICR_ICENABLER0,
                       1U << interrupt_id);
    __asm__ volatile("dsb sy" : : : "memory");
    return true;
}
