/*
 * Standalone Linux 6.6 Android 15 GKI (aarch64, KCFI + PAC + MODVERSIONS)
 * implementation of age_ring_map.ko requiring no kernel source tree.
 *
 * Run extract_gki_abi.py to generate gki_abi.h and kcfi_hashes.inc for any
 * target Android 15 GKI 6.6 device, or build directly using the verified
 * 6.6.118-android15-8 defaults below.
 */
#include <stdint.h>
#include <stddef.h>

#ifdef HAVE_GKI_ABI_H
#include "gki_abi.h"
#endif

/* Verified defaults: 6.6.118-android15-8-g350f378eb496-ab14943902-4k (tb322fc) */
#ifndef AGE_IPC_PHYS
#define AGE_IPC_PHYS                    (0xAF000000ULL)
#endif
#ifndef AGE_IPC_SIZE
#define AGE_IPC_SIZE                    (12ULL * 1024ULL * 1024ULL)
#endif
#ifndef AGE_RING_MAJOR
#define AGE_RING_MAJOR                  233U
#endif
#ifndef AGE_RING_MINOR
#define AGE_RING_MINOR                  0U
#endif
#ifndef AGE_RING_NAME
#define AGE_RING_NAME                   "msm_smem"
#endif

#ifndef GKI_MODULE_SIZE
#define GKI_MODULE_SIZE                 0x600U
#define GKI_MODULE_LIST_OFF             0x008U
#define GKI_MODULE_NAME_OFF             0x018U
#define GKI_MODULE_MKOBJ_OFF            0x068U
#define GKI_MODULE_INIT_OFF             0x188U
#define GKI_MODULE_EXIT_OFF             0x5b8U
#define GKI_KOBJ_SIZE                   0x060U

#define GKI_CDEV_SIZE                   0x088U
#define GKI_CDEV_OWNER_OFF              0x060U
#define GKI_CDEV_OPS_OFF                0x068U
#define GKI_CDEV_LIST_OFF               0x070U
#define GKI_CDEV_DEV_OFF                0x080U
#define GKI_CDEV_COUNT_OFF              0x084U

#define GKI_FOPS_SIZE                   0x108U
#define GKI_FOPS_LLSEEK_OFF             0x008U
#define GKI_FOPS_MMAP_OFF               0x058U
#define GKI_FOPS_OPEN_OFF               0x068U
#define GKI_FOPS_RELEASE_OFF            0x078U

#define GKI_VMA_START_OFF               0x000U
#define GKI_VMA_END_OFF                 0x008U
#define GKI_VMA_MM_OFF                  0x010U
#define GKI_VMA_PROT_OFF                0x018U
#define GKI_VMA_FLAGS_OFF               0x020U
#define GKI_VMA_PGOFF_OFF               0x078U

#define GKI_VERMAGIC                    "6.6.118-android15-8-g350f378eb496-ab14943902-4k SMP preempt mod_unload modversions aarch64"
#define GKI_SCMVERSION                  "g350f378eb496"

#define GKI_CRC_MODULE_LAYOUT            0x4e276f37ULL
#define GKI_CRC_REGISTER_CHRDEV_REGION   0x3fd78f3bULL
#define GKI_CRC_UNREGISTER_CHRDEV_REGION 0x6091b333ULL
#define GKI_CRC_CDEV_INIT                0x9089cd36ULL
#define GKI_CRC_CDEV_ADD                 0xe0da49dcULL
#define GKI_CRC_CDEV_DEL                 0x58491dc1ULL
#define GKI_CRC_REMAP_PFN_RANGE          0x776db39bULL
#define GKI_CRC_CAPABLE                  0xc6cbbc89ULL
#define GKI_CRC_KOBJECT_DEL              0xa7d60d36ULL
#define GKI_CRC_NOOP_LLSEEK              0x58fb8ca8ULL
#endif

#define MKDEV_LINUX(ma, mi) (((ma) << 20) | (mi))
#define PAGE_SHIFT     12U
#define CAP_SYS_ADMIN  21
#define EPERM          1
#define EAGAIN         11
#define EBUSY          16
#define EINVAL         22

#define VM_EXEC        0x00000004UL
#define VM_DONTCOPY    0x00020000UL
#define VM_DONTEXPAND  0x00040000UL
#define VM_DONTDUMP    0x04000000UL

struct list_head {
    struct list_head *next;
    struct list_head *prev;
};

struct module_stub {
    uint8_t pad0[GKI_MODULE_LIST_OFF];
    struct list_head list;
    char name[56];
    uint8_t pad1[GKI_MODULE_MKOBJ_OFF - (GKI_MODULE_NAME_OFF + 56U)];
    uint8_t mkobj_kobj[GKI_KOBJ_SIZE];
    uint8_t pad2[GKI_MODULE_INIT_OFF - (GKI_MODULE_MKOBJ_OFF + GKI_KOBJ_SIZE)];
    int (*init)(void);
    uint8_t pad3[GKI_MODULE_EXIT_OFF - (GKI_MODULE_INIT_OFF + 8U)];
    void (*exit)(void);
    uint8_t pad4[GKI_MODULE_SIZE - (GKI_MODULE_EXIT_OFF + 8U)];
} __attribute__((aligned(64)));

_Static_assert(sizeof(struct module_stub) == GKI_MODULE_SIZE, "module size");
_Static_assert(offsetof(struct module_stub, list) == GKI_MODULE_LIST_OFF, "list off");
_Static_assert(offsetof(struct module_stub, name) == GKI_MODULE_NAME_OFF, "name off");
_Static_assert(offsetof(struct module_stub, mkobj_kobj) == GKI_MODULE_MKOBJ_OFF, "mkobj off");
_Static_assert(offsetof(struct module_stub, init) == GKI_MODULE_INIT_OFF, "init off");
_Static_assert(offsetof(struct module_stub, exit) == GKI_MODULE_EXIT_OFF, "exit off");

struct cdev_stub {
    uint8_t kobj[GKI_CDEV_OWNER_OFF];
    struct module_stub *owner;
    const void *ops;
    struct list_head list;
    uint32_t dev;
    uint32_t count;
};
_Static_assert(sizeof(struct cdev_stub) == GKI_CDEV_SIZE, "cdev size");
_Static_assert(offsetof(struct cdev_stub, owner) == GKI_CDEV_OWNER_OFF, "cdev owner");

struct fops_stub {
    struct module_stub *owner;
    int64_t (*llseek)(void *, int64_t, int);
    uint8_t pad1[GKI_FOPS_MMAP_OFF - (GKI_FOPS_LLSEEK_OFF + 8U)];
    int (*mmap)(void *, void *);
    uint8_t pad2[GKI_FOPS_OPEN_OFF - (GKI_FOPS_MMAP_OFF + 8U)];
    int (*open)(void *, void *);
    uint8_t pad3[GKI_FOPS_RELEASE_OFF - (GKI_FOPS_OPEN_OFF + 8U)];
    int (*release)(void *, void *);
    uint8_t pad4[GKI_FOPS_SIZE - (GKI_FOPS_RELEASE_OFF + 8U)];
};
_Static_assert(sizeof(struct fops_stub) == GKI_FOPS_SIZE, "fops size");
_Static_assert(offsetof(struct fops_stub, llseek) == GKI_FOPS_LLSEEK_OFF, "llseek off");
_Static_assert(offsetof(struct fops_stub, mmap) == GKI_FOPS_MMAP_OFF, "mmap off");
_Static_assert(offsetof(struct fops_stub, open) == GKI_FOPS_OPEN_OFF, "open off");
_Static_assert(offsetof(struct fops_stub, release) == GKI_FOPS_RELEASE_OFF, "release off");

struct vma_stub {
    unsigned long vm_start;
    unsigned long vm_end;
    void *vm_mm;
    unsigned long vm_page_prot;
    unsigned long vm_flags;
    uint8_t pad[GKI_VMA_PGOFF_OFF - (GKI_VMA_FLAGS_OFF + 8U)];
    unsigned long vm_pgoff;
};
_Static_assert(offsetof(struct vma_stub, vm_page_prot) == GKI_VMA_PROT_OFF, "prot off");
_Static_assert(offsetof(struct vma_stub, vm_flags) == GKI_VMA_FLAGS_OFF, "flags off");
_Static_assert(offsetof(struct vma_stub, vm_pgoff) == GKI_VMA_PGOFF_OFF, "pgoff off");

/* Kernel exports */
extern int capable(int cap);
extern int remap_pfn_range(void *vma, unsigned long addr, unsigned long pfn,
                           unsigned long size, unsigned long prot);
extern int64_t noop_llseek(void *file, int64_t offset, int whence);
extern int register_chrdev_region(uint32_t from, unsigned count, const char *name);
extern void unregister_chrdev_region(uint32_t from, unsigned count);
extern void cdev_init(struct cdev_stub *cdev, const struct fops_stub *fops);
extern int cdev_add(struct cdev_stub *p, uint32_t dev, unsigned count);
extern void cdev_del(struct cdev_stub *p);
extern void kobject_del(void *kobj);

/* KCFI-prefixed entry wrappers defined in age_ring_kcfi.S */
extern int age_ring_open_kcfi(void *inode, void *file);
extern int age_ring_release_kcfi(void *inode, void *file);
extern int age_ring_mmap_kcfi(void *file, void *vma);
extern int init_module(void);
extern void cleanup_module(void);

static volatile int age_ring_opened = 0;
static uint32_t age_ring_dev = 0;
static struct cdev_stub age_ring_cdev;

__attribute__((section(".gnu.linkonce.this_module"), used))
struct module_stub __this_module = {
    .name = "age_ring_map",
    .init = init_module,
    .exit = cleanup_module,
};

static const struct fops_stub age_ring_fops = {
    .owner   = &__this_module,
    .llseek  = noop_llseek,
    .mmap    = age_ring_mmap_kcfi,
    .open    = age_ring_open_kcfi,
    .release = age_ring_release_kcfi,
};

int age_ring_open_impl(void *inode, void *file)
{
    int expected = 0;

    (void)inode;
    (void)file;
    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    if (!__atomic_compare_exchange_n(&age_ring_opened, &expected, 1, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return -EBUSY;
    return 0;
}

int age_ring_release_impl(void *inode, void *file)
{
    (void)inode;
    (void)file;
    __atomic_store_n(&age_ring_opened, 0, __ATOMIC_RELEASE);
    return 0;
}

int age_ring_mmap_impl(void *file, void *vma_ptr)
{
    struct vma_stub *vma = (struct vma_stub *)vma_ptr;
    unsigned long length = vma->vm_end - vma->vm_start;
    unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;

    (void)file;
    if (!length || offset > AGE_IPC_SIZE || length > AGE_IPC_SIZE - offset)
        return -EINVAL;
    if (vma->vm_flags & VM_EXEC)
        return -EPERM;

    vma->vm_flags |= (VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
    if (remap_pfn_range(vma, vma->vm_start,
                        (AGE_IPC_PHYS >> PAGE_SHIFT) + vma->vm_pgoff,
                        length, vma->vm_page_prot))
        return -EAGAIN;
    return 0;
}

#ifndef AGE_RING_NO_HIDE
static void age_ring_hide(void)
{
    struct list_head *l = &__this_module.list;

    kobject_del(&__this_module.mkobj_kobj);
    if (l->next != l && l->next && l->prev) {
        l->next->prev = l->prev;
        l->prev->next = l->next;
        l->next = l;
        l->prev = l;
    }
}
#endif

int age_ring_init_impl(void)
{
    uint32_t dev = MKDEV_LINUX(AGE_RING_MAJOR, AGE_RING_MINOR);
    int status = register_chrdev_region(dev, 1, AGE_RING_NAME);

    if (status)
        return status;
    cdev_init(&age_ring_cdev, &age_ring_fops);
    age_ring_cdev.owner = &__this_module;
    status = cdev_add(&age_ring_cdev, dev, 1);
    if (status) {
        unregister_chrdev_region(dev, 1);
        return status;
    }
    age_ring_dev = dev;
#ifndef AGE_RING_NO_HIDE
    age_ring_hide();
#endif
    return 0;
}

void age_ring_exit_impl(void)
{
    cdev_del(&age_ring_cdev);
    unregister_chrdev_region(age_ring_dev, 1);
}

struct modversion_info {
    uint64_t crc;
    char name[56];
};

__attribute__((section("__versions"), used, aligned(8)))
static const struct modversion_info ____versions[] = {
    { GKI_CRC_MODULE_LAYOUT,            "module_layout" },
    { GKI_CRC_REGISTER_CHRDEV_REGION,   "register_chrdev_region" },
    { GKI_CRC_UNREGISTER_CHRDEV_REGION, "unregister_chrdev_region" },
    { GKI_CRC_CDEV_INIT,                "cdev_init" },
    { GKI_CRC_CDEV_ADD,                 "cdev_add" },
    { GKI_CRC_CDEV_DEL,                 "cdev_del" },
    { GKI_CRC_REMAP_PFN_RANGE,          "remap_pfn_range" },
    { GKI_CRC_CAPABLE,                  "capable" },
    { GKI_CRC_KOBJECT_DEL,              "kobject_del" },
    { GKI_CRC_NOOP_LLSEEK,              "noop_llseek" },
};

#define MODINFO_STR(n, s) \
    __attribute__((section(".modinfo"), used, aligned(1))) \
    static const char __modinfo_##n[] = s

MODINFO_STR(license,  "license=GPL");
MODINFO_STR(desc,     "description=Arrogance IPC window mapping (Linux 6.6)");
MODINFO_STR(vermagic, "vermagic=" GKI_VERMAGIC);
MODINFO_STR(name,     "name=age_ring_map");
MODINFO_STR(scm,      "scmversion=" GKI_SCMVERSION);
MODINFO_STR(depends,  "depends=");
