// SPDX-License-Identifier: GPL-2.0
/*
 * age_ring_map - map the Arrogance IPC window into one privileged userspace
 * process.
 *
 * This module is deliberately not a command interface: it has no ioctl, no
 * read/write buffer and no kernel-side worker.  It only lets a root process
 * mmap the shared-memory window AGE already publishes (struct age_ipc_region
 * with the control ring), so that process can drive the ring directly.
 *
 * Access model:
 *   - device node is mode 0600, created by the normal misc device path;
 *   - open() requires CAP_SYS_ADMIN;
 *   - only one opener at a time, so no second process can race on the ring;
 *   - mmap() is limited to the IPC window, cannot be executable and is not
 *     inheritable across fork or dumped to core files.
 */
#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/module.h>

/* NP06J RedMagicOS on Y700 Gen 5: must match platforms/np06j.mk derived AGE_IPC_ADDR (0xCE800000) / AGE_IPC_SIZE (12 MiB). */
#define AGE_IPC_PHYS 0xCE800000ULL
#define AGE_IPC_SIZE (12ULL * 1024ULL * 1024ULL)

/*
 * 不走 misc：misc_open() 靠 misc_list 找设备，一删表项就打不开。
 * 这里注册独立 chrdev，名子用厂商风格，节点完全由 userspace 临时创建。
 */
#define AGE_RING_MAJOR 233
#define AGE_RING_MINOR 0
#define AGE_RING_NAME "msm_smem"

static atomic_t age_ring_opened = ATOMIC_INIT(0);

static int age_ring_open(struct inode *inode, struct file *file)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (atomic_cmpxchg(&age_ring_opened, 0, 1) != 0)
		return -EBUSY;
	return 0;
}

static int age_ring_release(struct inode *inode, struct file *file)
{
	atomic_set(&age_ring_opened, 0);
	return 0;
}

static int age_ring_mmap(struct file *file, struct vm_area_struct *vma)
{
	unsigned long length = vma->vm_end - vma->vm_start;
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;

	if (!length || offset > AGE_IPC_SIZE ||
	    length > AGE_IPC_SIZE - offset)
		return -EINVAL;
	if (vma->vm_flags & VM_EXEC)
		return -EPERM;

	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	if (remap_pfn_range(vma, vma->vm_start,
			    (AGE_IPC_PHYS >> PAGE_SHIFT) + vma->vm_pgoff,
			    length, vma->vm_page_prot))
		return -EAGAIN;
	return 0;
}

static const struct file_operations age_ring_fops = {
	.owner = THIS_MODULE,
	.open = age_ring_open,
	.release = age_ring_release,
	.mmap = age_ring_mmap,
	.llseek = noop_llseek,
};

static dev_t age_ring_dev;
static struct cdev age_ring_cdev;

/*
 * 隐藏模块自身，paradise 的做法再加一层：
 *   - kobject_del 去掉 /sys/module/age_ring_map；
 *   - list_del_init(&THIS_MODULE->list) 摘出模块链表，/proc/modules 与
 *     /proc/kallsyms 的模块符号都遍历这张表，一并看不到。
 * 副作用：模块从此不能 rmmod，迭代靠重启。
 */
static void age_ring_hide(void)
{
	kobject_del(&THIS_MODULE->mkobj.kobj);
	if (!list_empty(&THIS_MODULE->list))
		list_del_init(&THIS_MODULE->list);
}

static int __init age_ring_init(void)
{
	int status;

	status = register_chrdev_region(MKDEV(AGE_RING_MAJOR, AGE_RING_MINOR), 1,
					AGE_RING_NAME);
	if (status)
		return status;
	cdev_init(&age_ring_cdev, &age_ring_fops);
	age_ring_cdev.owner = THIS_MODULE;
	status = cdev_add(&age_ring_cdev,
			  MKDEV(AGE_RING_MAJOR, AGE_RING_MINOR), 1);
	if (status) {
		unregister_chrdev_region(MKDEV(AGE_RING_MAJOR, AGE_RING_MINOR), 1);
		return status;
	}
	age_ring_dev = MKDEV(AGE_RING_MAJOR, AGE_RING_MINOR);
	age_ring_hide();
	return 0;
}

static void __exit age_ring_exit(void)
{
	cdev_del(&age_ring_cdev);
	unregister_chrdev_region(age_ring_dev, 1);
}

module_init(age_ring_init);
module_exit(age_ring_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Arrogance IPC window mapping");
