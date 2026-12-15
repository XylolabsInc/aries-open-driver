/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Character Device & ioctl Dispatch
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-16.
 */

#include <linux/cdev.h>
#include <linux/dma-direction.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "aries_compat.h"
#include "aries_open.h"

const struct rhashtable_params aries_proc_rht_params = {
	.key_len = sizeof(pid_t),
	.key_offset = offsetof(struct aries_proc_ctx, pid),
	.head_offset = offsetof(struct aries_proc_ctx, node),
};

static void proc_free_cb(void *ptr, void *arg)
{
	(void)arg;
	kfree(ptr);
}

/* Normalise boolean bytes copied from userspace to strict 0/1 values */
static void sanitize_core_selection(struct aries_core_selection *sel)
{
	u8 *raw = (u8 *)sel->cores;
	int i;

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++)
		sel->cores[i] = (raw[i] != 0);
}

static int aries_cdev_open(struct inode *inode, struct file *filp)
{
	struct aries_open_dev *adev = container_of(inode->i_cdev, struct aries_open_dev, cdev);
	struct aries_open_file *afp;
	struct aries_proc_ctx *proc = NULL;
	pid_t tgid = current->tgid;
	int ret;

	down_read(&adev->io_sem);
	if (!aries_open_confirm_online(adev)) {
		up_read(&adev->io_sem);
		return -ENODEV;
	}

	afp = kzalloc(sizeof(*afp), GFP_KERNEL);
	if (!afp) {
		up_read(&adev->io_sem);
		return -ENOMEM;
	}

	aries_dev_get(adev);

	afp->adev = adev;
	afp->monitor_mode = ((filp->f_flags & O_SYNC) == O_SYNC);
	atomic64_set(&afp->pinned_bytes, 0);
	filp->private_data = afp;

	if (afp->monitor_mode) {
		mutex_lock(&adev->dev_lock);
		adev->info.driver.ref_count.monitor++;
		mutex_unlock(&adev->dev_lock);
		up_read(&adev->io_sem);
		return 0;
	}

	ret = rhashtable_init(&afp->dma_ctxs, &aries_dma_rht_params);
	if (ret < 0)
		goto err_put;
	afp->dma_ht_init = true;

	ret = rhashtable_init(&afp->ddr_allocs, &aries_ddr_rht_params);
	if (ret < 0)
		goto err_free_dma_ht;
	afp->ddr_ht_init = true;

	mutex_lock(&adev->dev_lock);
	proc = rhashtable_lookup_fast(&adev->proc_table, &tgid, aries_proc_rht_params);
	if (!proc) {
		proc = kzalloc(sizeof(*proc), GFP_KERNEL);
		if (!proc) {
			ret = -ENOMEM;
			mutex_unlock(&adev->dev_lock);
			goto err_free_ddr_ht;
		}
		proc->pid = tgid;
		atomic_set(&proc->refcount, 1);
		atomic_set(&proc->infer_count, 0);
		atomic64_set(&proc->mem_used, 0);
		ret = rhashtable_insert_fast(&adev->proc_table, &proc->node, aries_proc_rht_params);
		if (ret < 0) {
			kfree(proc);
			mutex_unlock(&adev->dev_lock);
			goto err_free_ddr_ht;
		}
		adev->proc_count++;
	} else {
		atomic_inc(&proc->refcount);
	}
	afp->proc = proc;

		if (atomic_inc_return(&adev->active_fds) == 1 &&
		    atomic_read(&adev->active_mmaps) == 0)
			aries_hw_set_active(adev, true);
	adev->info.driver.ref_count.active++;
	mutex_unlock(&adev->dev_lock);

	up_read(&adev->io_sem);
	return 0;

err_free_ddr_ht:
	rhashtable_destroy(&afp->ddr_allocs);
	afp->ddr_ht_init = false;
err_free_dma_ht:
	rhashtable_destroy(&afp->dma_ctxs);
	afp->dma_ht_init = false;
err_put:
	kfree(afp);
	up_read(&adev->io_sem);
	aries_dev_put(adev);
	return ret;
}

static int aries_cdev_release(struct inode *inode, struct file *filp)
{
	struct aries_open_file *afp = filp->private_data;
	struct aries_open_dev *adev;

	(void)inode;
	if (!afp)
		return 0;

	adev = afp->adev;

	down_read(&adev->io_sem);
	aries_snapshot_release(adev, afp);

	if (!afp->monitor_mode) {
		aries_core_unlock_all(adev, afp);
		aries_mm_free_all(adev, afp);
		aries_dma_free_all_user(afp);

		mutex_lock(&adev->dev_lock);
		if (atomic_dec_return(&adev->active_fds) == 0 &&
		    atomic_read(&adev->active_mmaps) == 0 &&
		    !atomic_read(&adev->removing))
			aries_hw_set_active(adev, false);
		if (adev->info.driver.ref_count.active > 0)
			adev->info.driver.ref_count.active--;

		if (afp->proc && atomic_dec_return(&afp->proc->refcount) == 0) {
			rhashtable_remove_fast(&adev->proc_table, &afp->proc->node,
					       aries_proc_rht_params);
			kfree(afp->proc);
			if (adev->proc_count > 0)
				adev->proc_count--;
		}
		mutex_unlock(&adev->dev_lock);
	} else {
		mutex_lock(&adev->dev_lock);
		if (adev->info.driver.ref_count.monitor > 0)
			adev->info.driver.ref_count.monitor--;
		mutex_unlock(&adev->dev_lock);
	}
	up_read(&adev->io_sem);

	kfree(afp);
	aries_dev_put(adev);
	return 0;
}

static ssize_t aries_cdev_rw(struct file *filp, char __user *buf, size_t count,
			     loff_t *f_pos, bool write)
{
	struct aries_open_file *afp = filp->private_data;
	struct aries_open_dev *adev = afp->adev;
	loff_t off = *f_pos;
	ssize_t ret;

	if (count == 0)
		return 0;
	if (off < 0)
		return -EINVAL;
	if (afp->monitor_mode && write)
		return -EACCES;

	down_read(&adev->io_sem);
	if (!aries_open_dev_online_fast(adev)) {
		up_read(&adev->io_sem);
		return -ENODEV;
	}

	if (off >= (loff_t)ARIES_DRAM_BASE_ADDR ||
	    (off >= (loff_t)ARIES_INTERNAL_START && off < (loff_t)ARIES_INTERNAL_END &&
	     count != sizeof(u32))) {
		if (afp->monitor_mode) {
			ret = -EACCES;
		} else {
			ret = aries_dma_direct_rw(afp, buf, count, off,
						  write ? DMA_TO_DEVICE : DMA_FROM_DEVICE);
		}
	} else if ((off >= (loff_t)ARIES_NPU_REG_START && off < (loff_t)ARIES_NPU_REG_END) ||
		   (off >= (loff_t)ARIES_SYS_REG_START && off < (loff_t)ARIES_SYS_REG_END) ||
		   (off >= (loff_t)ARIES_INTERNAL_START && off < (loff_t)ARIES_INTERNAL_END)) {
		ret = aries_pci_bar_rw(adev, buf, count, off, write);
	} else {
		ret = -EINVAL;
	}
	up_read(&adev->io_sem);

	if (ret > 0)
		*f_pos += ret;
	return ret;
}

static ssize_t aries_cdev_read(struct file *filp, char __user *buf, size_t count, loff_t *f_pos)
{
	return aries_cdev_rw(filp, buf, count, f_pos, false);
}

static ssize_t aries_cdev_write(struct file *filp, const char __user *buf, size_t count,
				loff_t *f_pos)
{
	return aries_cdev_rw(filp, (char __user *)buf, count, f_pos, true);
}

static int aries_cdev_mmap(struct file *filp, struct vm_area_struct *vma)
{
	struct aries_open_file *afp = filp->private_data;
	struct aries_open_dev *adev = afp->adev;

	if (afp->monitor_mode)
		return -EACCES;

	/* Do not take io_sem here (avoids mmap_lock <-> io_sem lock-order inversion) */
	return aries_pci_mmap_bar(adev, filp, vma);
}

static long handle_fast_info(struct aries_open_dev *adev, unsigned long arg)
{
	struct aries_open_fast_info info;
	u64 ddr_total = 0, ddr_free = 0;

	memset(&info, 0, sizeof(info));
	aries_mm_stats(adev, &ddr_total, &ddr_free);

	info.abi_version = ARIES_OPEN_FAST_ABI_VERSION;
	info.poll_dma_threshold = aries_poll_dma_threshold;
	info.feature_flags = ARIES_OPEN_FEAT_POLLED_DMA |
			     ARIES_OPEN_FEAT_BATCH_CQ |
			     ARIES_OPEN_FEAT_HOTPLUG_SAFE;
	if (adev->hwmon_dev)
		info.feature_flags |= ARIES_OPEN_FEAT_HWMON;
	if (adev->irq_vectors >= 32)
		info.feature_flags |= ARIES_OPEN_FEAT_MSIX_MULTI;

	info.msi_vectors = (u32)adev->irq_vectors;
	info.ddr_banks = (u32)adev->ddr.num_banks;
	info.ddr_total_bytes = ddr_total;
	info.ddr_free_bytes = ddr_free;

	mutex_lock(&adev->dev_lock);
	info.active_fds = adev->info.driver.ref_count.active;
	info.monitor_fds = adev->info.driver.ref_count.monitor;
	mutex_unlock(&adev->dev_lock);

	info.hwmon_registered = adev->hwmon_dev ? 1U : 0U;
	info.max_dma_bytes = (u32)aries_dma_max_single_bytes();

	if (copy_to_user((void __user *)arg, &info, sizeof(info)))
		return -EFAULT;
	return 0;
}

static long handle_get_monitor_info(struct aries_open_dev *adev, unsigned long arg)
{
	struct aries_core_monitor_req req;
	struct aries_core_monitor_req __user *ureq = (struct aries_core_monitor_req __user *)arg;
	size_t ring_bytes = sizeof(struct time_est) * TOTAL_TIME_QUEUE_ENTRIES * ARIES_NUM_ALL_CORES;
	struct time_est *ring_copy;
	int head_copy[ARIES_NUM_ALL_CORES];
	long ret = 0;

	if (copy_from_user(&req, ureq, sizeof(req.npu_ts_us)))
		return -EFAULT;

	ring_copy = kvmalloc(ring_bytes, GFP_KERNEL);
	if (!ring_copy)
		return -ENOMEM;

	mutex_lock(&adev->ts_lock);
	if (!adev->ts_ring) {
		mutex_unlock(&adev->ts_lock);
		kvfree(ring_copy);
		return -ENODEV;
	}
	aries_core_flush_ts_locked(adev);
	memcpy(head_copy, adev->ts_head, sizeof(head_copy));
	memcpy(ring_copy, adev->ts_ring, ring_bytes);
	mutex_unlock(&adev->ts_lock);

	/* Copy to userspace strictly outside ts_lock */
	if (copy_to_user(ureq->idx_head, head_copy, sizeof(head_copy)) ||
	    copy_to_user((void __user *)req.npu_ts_us, ring_copy, ring_bytes))
		ret = -EFAULT;

	kvfree(ring_copy);
	return ret;
}

static long aries_cdev_ioctl_locked(struct aries_open_file *afp, unsigned int cmd,
				    unsigned long arg)
{
	struct aries_open_dev *adev = afp->adev;
	long ret = 0;

	switch (cmd) {
	case ARIES_IOC_RESET:
		return -ENOTTY;

	case ARIES_IOC_DRIVER_INFO: {
		struct aries_driver_info snap;

		if (!aries_open_confirm_online(adev))
			return -ENODEV;
		mutex_lock(&adev->dev_lock);
		snap = adev->info;
		mutex_unlock(&adev->dev_lock);
		if (copy_to_user((void __user *)arg, &snap, sizeof(snap)))
			return -EFAULT;
		return 0;
	}

	case ARIES_IOC_LOCK_CORES: {
		struct aries_core_selection_with_mode req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		sanitize_core_selection(&req.selection);
		ret = aries_core_lock(adev, &req, afp);
		if (ret < 0)
			return ret;
		if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
			aries_core_unlock(adev, &req.selection, afp);
			return -EFAULT;
		}
		return 0;
	}

	case ARIES_IOC_UNLOCK_CORES: {
		struct aries_core_selection sel;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&sel, (void __user *)arg, sizeof(sel)))
			return -EFAULT;
		sanitize_core_selection(&sel);
		return aries_core_unlock(adev, &sel, afp);
	}

	case ARIES_IOC_POST_INFER: {
		struct aries_core_selection sel;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&sel, (void __user *)arg, sizeof(sel)))
			return -EFAULT;
		sanitize_core_selection(&sel);
		return aries_core_post_infer(adev, &sel, afp);
	}

	case ARIES_IOC_POST_INFER_CQ: {
		struct aries_core_selection_with_value req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		sanitize_core_selection(&req.selection);
		return aries_core_post_infer_cq(adev, &req, afp);
	}

	case ARIES_IOC_WAIT_DONE: {
		struct aries_core_selection_with_timeout req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		sanitize_core_selection(&req.selection);
		return aries_core_wait_done(adev, &req, afp);
	}

	case ARIES_IOC_GET_SIGNAL_TYPE:
		if (!aries_open_confirm_online(adev))
			return -ENODEV;
		return (long)adev->signal_mode;
	case ARIES_IOC_GET_TEMPERATURE:
		return aries_tel_temp_bus(adev);
	case ARIES_IOC_GET_TEMPERATURE_MISC:
		return aries_tel_temp_misc(adev);
	case ARIES_IOC_GET_CHIP_ID:
		return aries_tel_chip_id(adev);
	case ARIES_IOC_GET_CLOCK_NPU:
		return aries_tel_clock_npu(adev);
	case ARIES_IOC_GET_CLOCK_NOC:
		return aries_tel_clock_noc(adev);
	case ARIES_IOC_GET_CRC:
		if (!aries_open_confirm_online(adev))
			return -ENODEV;
		return (long)aries_tel_fw_crc(adev);
	case ARIES_IOC_GET_TOTAL_POWER:
		return aries_tel_power(adev, ARIES_PWR_MW, false);
	case ARIES_IOC_GET_TOTAL_CURRENT:
		return aries_tel_power(adev, ARIES_PWR_MA, false);
	case ARIES_IOC_GET_TOTAL_VOLTAGE:
		return aries_tel_power(adev, ARIES_PWR_MV, false);
	case ARIES_IOC_GET_EXTRA_POWER:
		return aries_tel_power(adev, ARIES_PWR_MW, true);
	case ARIES_IOC_GET_EXTRA_CURRENT:
		return aries_tel_power(adev, ARIES_PWR_MA, true);
	case ARIES_IOC_GET_EXTRA_VOLTAGE:
		return aries_tel_power(adev, ARIES_PWR_MV, true);
	case ARIES_IOC_GET_FAN_DUTY:
		return aries_tel_fan_duty(adev);
	case ARIES_IOC_SET_PMIC_ID:
		if (afp->monitor_mode)
			return -ENOTTY;
		if (arg > 2UL)
			return -EINVAL;
		return aries_tel_set_extra_pmic(adev, (int)arg);
	case ARIES_IOC_GET_PMIC_ID:
		return aries_tel_get_extra_pmic(adev);
	case ARIES_IOC_GET_FD_COUNT:
		if (!aries_open_confirm_online(adev))
			return -ENODEV;
		return atomic_read(&adev->active_fds);

	case ARIES_IOC_GET_MONITOR_INFO:
		if (!aries_open_confirm_online(adev))
			return -ENODEV;
		return handle_get_monitor_info(adev, arg);

	case ARIES_IOC_ALLOC_NPU_DDR: {
		aries_memory req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		ret = aries_mm_alloc(adev, afp, &req);
		if (ret < 0)
			return ret;
		if (copy_to_user((void __user *)arg, &req, sizeof(req))) {
			aries_mm_free(adev, afp, req.phy_addr);
			return -EFAULT;
		}
		return 0;
	}

	case ARIES_IOC_FREE_NPU_DDR: {
		aries_memory req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		return aries_mm_free(adev, afp, req.phy_addr);
	}

	case ARIES_IOC_CAPTURE_SNAPSHOT:
		aries_snapshot_capture(adev, afp);
		return 0;

	case ARIES_IOC_RELEASE_SNAPSHOT:
		aries_snapshot_release(adev, afp);
		return 0;

	case ARIES_IOC_READ_SNAPSHOT: {
		struct aries_snapshot_result out;

		ret = aries_snapshot_read(adev, afp, &out);
		if (ret < 0)
			return ret;
		if (copy_to_user((void __user *)arg, &out, sizeof(out)))
			return -EFAULT;
		return 0;
	}

	case ARIES_IOC_DMA_ALLOC: {
		aries_dma_memory req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		if (req.byte_size == 0)
			return -EINVAL;
		if (req.direction != DMA_BIDIRECTIONAL &&
		    req.direction != DMA_TO_DEVICE &&
		    req.direction != DMA_FROM_DEVICE)
			return -EINVAL;
		return aries_dma_alloc_user(afp, &req);
	}

	case ARIES_IOC_DMA_FREE: {
		aries_dma_memory req;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
			return -EFAULT;
		return aries_dma_free_user(afp, &req);
	}

	case ARIES_IOC_DMA_TRANSACTION: {
		aries_dma_job job;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&job, (void __user *)arg, sizeof(job)))
			return -EFAULT;
		if (job.byte_size == 0)
			return -EINVAL;
		if (job.direction != DMA_TO_DEVICE && job.direction != DMA_FROM_DEVICE)
			return -EINVAL;
		return aries_dma_exec_job(afp, &job, false, false, 0);
	}

	/* FAST_ABI v1 ioctls */
	case ARIES_OPEN_IOC_FAST_INFO:
		if (!aries_open_confirm_online(adev))
			return -ENODEV;
		return handle_fast_info(adev, arg);

	case ARIES_OPEN_IOC_DMA_POLL: {
		struct aries_open_dma_poll_job pjob;
		aries_dma_job job;

		if (afp->monitor_mode)
			return -ENOTTY;
		if (copy_from_user(&pjob, (void __user *)arg, sizeof(pjob)))
			return -EFAULT;
		if (pjob.byte_size == 0)
			return -EINVAL;
		if (pjob.direction != DMA_TO_DEVICE && pjob.direction != DMA_FROM_DEVICE)
			return -EINVAL;

		memset(&job, 0, sizeof(job));
		job.phy_addr = pjob.phy_addr;
		job.user_ptr = pjob.user_ptr;
		job.byte_size = pjob.byte_size;
		job.byte_offset = pjob.byte_offset;
		job.direction = pjob.direction;

		return aries_dma_exec_job(afp, &job,
					  (pjob.flags & ARIES_OPEN_DMA_FORCE_IRQ) == 0,
					  (pjob.flags & ARIES_OPEN_DMA_FORCE_IRQ) != 0,
					  pjob.poll_timeout_us);
	}

	case ARIES_OPEN_IOC_SUBMIT_BATCH: {
		struct aries_open_cq_batch *batch;

		if (afp->monitor_mode)
			return -ENOTTY;
		batch = kmalloc(sizeof(*batch), GFP_KERNEL);
		if (!batch)
			return -ENOMEM;
		if (copy_from_user(batch, (void __user *)arg, sizeof(*batch))) {
			kfree(batch);
			return -EFAULT;
		}
		ret = aries_core_submit_batch(adev, batch, afp);
		if (copy_to_user((void __user *)arg, batch, sizeof(*batch)))
			ret = -EFAULT;
		kfree(batch);
		return ret;
	}

	default:
		return -ENOTTY;
	}
}

static long aries_cdev_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct aries_open_file *afp = filp->private_data;
	struct aries_open_dev *adev = afp->adev;
	long ret;

	down_read(&adev->io_sem);
	if (!aries_open_dev_online_fast(adev)) {
		up_read(&adev->io_sem);
		return -ENODEV;
	}
	ret = aries_cdev_ioctl_locked(afp, cmd, arg);
	up_read(&adev->io_sem);
	return ret;
}

static const struct file_operations aries_open_fops = {
	.owner = THIS_MODULE,
	.open = aries_cdev_open,
	.release = aries_cdev_release,
	.read = aries_cdev_read,
	.write = aries_cdev_write,
	.mmap = aries_cdev_mmap,
	.unlocked_ioctl = aries_cdev_ioctl,
};

int aries_cdev_init_state(struct aries_open_dev *adev)
{
	int ret;

	BUILD_BUG_ON(sizeof(struct aries_driver_info) != 128);
	BUILD_BUG_ON(sizeof(struct aries_core_selection) != 10);
	BUILD_BUG_ON(sizeof(struct aries_core_selection_with_mode) != 32);
	BUILD_BUG_ON(sizeof(struct aries_core_selection_with_value) != 16);
	BUILD_BUG_ON(sizeof(struct time_est) != 24);
	BUILD_BUG_ON(sizeof(struct process_info) != 16);
	BUILD_BUG_ON(sizeof(struct aries_snapshot_result) != 24);
#ifdef CONFIG_64BIT
	BUILD_BUG_ON(sizeof(struct aries_core_selection_with_timeout) != 24);
	BUILD_BUG_ON(sizeof(struct aries_core_monitor_req) != 48);
	BUILD_BUG_ON(sizeof(aries_memory) != 32);
	BUILD_BUG_ON(sizeof(aries_dma_memory) != 32);
	BUILD_BUG_ON(sizeof(aries_dma_job) != 40);
#endif
	BUILD_BUG_ON(sizeof(struct aries_open_fast_info) != 72);
	BUILD_BUG_ON(sizeof(struct aries_open_dma_poll_job) != 40);
	BUILD_BUG_ON(sizeof(struct aries_open_cq_batch) != 528);

	ret = rhashtable_init(&adev->proc_table, &aries_proc_rht_params);
	if (ret < 0)
		return ret;
	adev->proc_ht_init = true;
	adev->proc_count = 0;
	return 0;
}

void aries_cdev_destroy_state(struct aries_open_dev *adev)
{
	if (!adev->proc_ht_init)
		return;
	rhashtable_free_and_destroy(&adev->proc_table, proc_free_cb, NULL);
	adev->proc_ht_init = false;
}

int aries_cdev_register(struct aries_open_dev *adev, struct class *cls, int major, int minor)
{
	int ret;

	adev->dev.devt = MKDEV(major, minor);
	adev->dev.class = cls;
	adev->dev.parent = &adev->pdev->dev;
	adev->dev.groups = aries_chip_attr_groups;
	dev_set_drvdata(&adev->dev, adev);

	ret = dev_set_name(&adev->dev, "%s%d", ARIES_OPEN_DEVICE_NAME, minor);
	if (ret < 0)
		return ret;

	cdev_init(&adev->cdev, &aries_open_fops);
	adev->cdev.owner = THIS_MODULE;

	ret = cdev_device_add(&adev->cdev, &adev->dev);
	if (ret < 0)
		return ret;

	aries_hw_set_active(adev, false);
	return 0;
}

void aries_cdev_unregister(struct aries_open_dev *adev)
{
	if (aries_open_pci_online(adev->pdev))
		aries_hw_set_active(adev, true);
	cdev_device_del(&adev->cdev, &adev->dev);
}
