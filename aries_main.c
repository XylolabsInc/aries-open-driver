/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Module Entry & PCI Lifecycle
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-15.
 */

#include <linux/idr.h>
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/slab.h>

#include "aries_compat.h"
#include "aries_open.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Jiyong Youn <01@0101010101.com>");
MODULE_DESCRIPTION("Open Linux PCIe driver for Mobilint ARIES / MLA100 NPU");
MODULE_VERSION("1.15.0-open2");

unsigned int aries_poll_dma_threshold = 65536;
module_param_named(poll_dma_threshold, aries_poll_dma_threshold, uint, 0644);
MODULE_PARM_DESC(poll_dma_threshold,
		 "Max transfer size in bytes using polled DMA fast path (0 disables; default 65536)");

unsigned int aries_msi_vectors_req = 32;
module_param_named(msi_vectors, aries_msi_vectors_req, uint, 0444);
MODULE_PARM_DESC(msi_vectors,
		 "Requested MSI/MSI-X vector count (1..32, auto-falls back to 1; default 32)");

unsigned long aries_max_dma_bytes = ARIES_DMA_MAX_XFER_DEFAULT;
module_param_named(max_dma_bytes, aries_max_dma_bytes, ulong, 0644);
MODULE_PARM_DESC(max_dma_bytes,
		 "Max bytes per single DMA allocation/transfer (default 256 MiB, max 1 GiB)");

static int aries_major;
static struct class *aries_class;
static DEFINE_IDA(aries_minor_ida);

/* Bind strictly Mobilint ARIES PCIe ID (prototypes can bind via sysfs new_id) */
static const struct pci_device_id aries_open_pci_ids[] = {
	{ PCI_DEVICE(ARIES_PCI_VID_MOBILINT, ARIES_PCI_DID_ARIES) },
	{ 0 }
};
MODULE_DEVICE_TABLE(pci, aries_open_pci_ids);

void aries_dev_get(struct aries_open_dev *adev)
{
	get_device(&adev->dev);
}

void aries_dev_put(struct aries_open_dev *adev)
{
	put_device(&adev->dev);
}

static void aries_device_release(struct device *dev)
{
	struct aries_open_dev *adev = container_of(dev, struct aries_open_dev, dev);
	struct pci_dev *pdev = adev->pdev;
	int minor = adev->index;

	if (!atomic_read(&adev->dma_quarantined) || adev->dma_reset_verified) {
		aries_dma_drain_graveyard(adev);
	} else {
		dev_err(&pdev->dev,
			"skipping DMA graveyard drain without verified PCI function reset; intentionally leaking quarantined mappings\n");
	}
	aries_pci_revoke_mmaps(adev, false);
	aries_cdev_destroy_state(adev);
	aries_mm_destroy(adev);
	aries_core_destroy(adev);
	mutex_destroy(&adev->mmap_list_lock);
	mutex_destroy(&adev->graveyard_lock);
	mutex_destroy(&adev->dev_lock);
	if (minor >= 0)
		ida_free(&aries_minor_ida, minor);
	if (pdev)
		pci_dev_put(pdev);
	kfree(adev);
}

static int aries_open_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct aries_open_dev *adev;
	int minor, ret;

	dev_info(&pdev->dev, "probing Mobilint ARIES PCIe device %04x:%04x\n",
		 id->vendor, id->device);

	minor = ida_alloc_range(&aries_minor_ida, 0, ARIES_OPEN_MINOR_MAX - 1, GFP_KERNEL);
	if (minor < 0)
		return minor;

	adev = kzalloc(sizeof(*adev), GFP_KERNEL);
	if (!adev) {
		ida_free(&aries_minor_ida, minor);
		return -ENOMEM;
	}

	adev->pdev = pci_dev_get(pdev);
	adev->index = minor;
	atomic_set(&adev->removing, 0);
	atomic_set(&adev->active_fds, 0);
	atomic_set(&adev->active_mmaps, 0);
	mutex_init(&adev->dev_lock);
	mutex_init(&adev->mmap_list_lock);
	INIT_LIST_HEAD(&adev->mmap_inodes);
	init_rwsem(&adev->io_sem);

	device_initialize(&adev->dev);
	adev->dev.release = aries_device_release;
	pci_set_drvdata(pdev, adev);

	aries_dma_init(adev);

	ret = aries_core_init(adev);
	if (ret < 0)
		goto err_put;

	ret = aries_cdev_init_state(adev);
	if (ret < 0)
		goto err_put;

	ret = aries_pci_hw_init(adev);
	if (ret < 0)
		goto err_put;

	ret = aries_mm_init(adev);
	if (ret < 0)
		goto err_pci;

	/*
	 * cdev_device_add() can expose the fops even on failure. Keep opens
	 * behind the initial clock gate and any late probe rollback.
	 */
	down_write(&adev->io_sem);
	ret = aries_cdev_register(adev, aries_class, aries_major, minor);
	if (ret < 0)
		goto err_publish;

	ret = aries_hwmon_and_sysfs_init(adev);
	if (ret < 0)
		goto err_cdev;

	up_write(&adev->io_sem);
	return 0;

err_cdev:
	aries_cdev_unregister(adev);
err_publish:
	atomic_set(&adev->removing, 1);
	up_write(&adev->io_sem);
err_pci:
	aries_pci_hw_cleanup(adev);
err_put:
	pci_set_drvdata(pdev, NULL);
	put_device(&adev->dev);
	return ret;
}

static void aries_open_remove(struct pci_dev *pdev)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	if (!adev)
		return;

	/* Signal removal and wake all sleeping waiters before taking io_sem write lock */
	atomic_set(&adev->removing, 1);
	aries_core_wake_all(adev);
	aries_dma_wake_all(adev);

	down_write(&adev->io_sem);
	aries_pci_revoke_mmaps(adev, false);

	/* Serialize with any concurrent vm_ops->close before unmapping BARs */
	mutex_lock(&adev->dev_lock);
	mutex_unlock(&adev->dev_lock);

	aries_hwmon_and_sysfs_cleanup(adev);
	aries_cdev_unregister(adev);
	aries_pci_hw_cleanup(adev);
	up_write(&adev->io_sem);

	pci_set_drvdata(pdev, NULL);
	put_device(&adev->dev);
}

static void aries_open_shutdown(struct pci_dev *pdev)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	if (!adev)
		return;

	atomic_set(&adev->removing, 1);
	aries_core_wake_all(adev);
	aries_dma_wake_all(adev);

	down_write(&adev->io_sem);
	aries_pci_revoke_mmaps(adev, false);
	if (adev->pci_enabled && adev->bar_dma && aries_open_pci_online(pdev)) {
		iowrite32(0x0, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
		aries_dma_stop_all(adev);
	}
	pci_clear_master(pdev);
	up_write(&adev->io_sem);
}

static pci_ers_result_t aries_err_detected(struct pci_dev *pdev, pci_channel_state_t state)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	dev_warn(&pdev->dev, "PCIe channel error detected (state=%d)\n", state);

	if (!adev)
		return PCI_ERS_RESULT_DISCONNECT;

	if (adev->pci_enabled)
		pci_clear_master(pdev);
	atomic_set(&adev->removing, 1);
	aries_core_wake_all(adev);
	aries_dma_wake_all(adev);

	/* Finish stop/quarantine decisions before the PCI core can reset us. */
	down_write(&adev->io_sem);
	aries_pci_revoke_mmaps(adev, true);
	if (state != pci_channel_io_perm_failure && adev->pci_enabled) {
		pci_disable_device(pdev);
		adev->pci_enabled = false;
	}
	up_write(&adev->io_sem);
	if (state == pci_channel_io_perm_failure)
		return PCI_ERS_RESULT_DISCONNECT;
	return PCI_ERS_RESULT_NEED_RESET;
}

static pci_ers_result_t aries_slot_reset(struct pci_dev *pdev)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	/* A slot reset callback alone is not proof of a function reset. */
	if (!adev || atomic_read(&adev->dma_quarantined)) {
		dev_err(&pdev->dev, "refusing PCIe recovery with unverified DMA state\n");
		return PCI_ERS_RESULT_DISCONNECT;
	}
	if (pci_enable_device(pdev))
		return PCI_ERS_RESULT_DISCONNECT;
	adev->pci_enabled = true;
	pci_restore_state(pdev);
	pci_clear_master(pdev);
	if (pci_save_state(pdev))
		return PCI_ERS_RESULT_DISCONNECT;
	return PCI_ERS_RESULT_RECOVERED;
}

static void aries_err_resume(struct pci_dev *pdev)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	if (!adev || !adev->pci_enabled)
		return;

	/* Older PCI cores only mark the channel online just before resume. */
	down_write(&adev->io_sem);
	if (atomic_read(&adev->dma_dead) || aries_dma_stop_all(adev)) {
		dev_err(&pdev->dev, "DMA unavailable after PCIe recovery, keeping I/O disabled\n");
		goto out;
	}
	pci_set_master(pdev);
	/* Refaults must wait for the post-reset clock and IRQ state. */
	mutex_lock(&adev->mmap_list_lock);
	atomic_set(&adev->removing, 0);
	mutex_lock(&adev->dev_lock);
	aries_hw_set_active(adev, atomic_read(&adev->active_fds) != 0 ||
				  atomic_read(&adev->active_mmaps) != 0);
	mutex_unlock(&adev->dev_lock);
	aries_pci_hw_resume(adev);
	mutex_unlock(&adev->mmap_list_lock);
	aries_core_wake_all(adev);
	aries_dma_wake_all(adev);
out:
	up_write(&adev->io_sem);
}

static const struct pci_error_handlers aries_open_err_handlers = {
	.error_detected = aries_err_detected,
	.slot_reset = aries_slot_reset,
	.resume = aries_err_resume,
};

static int aries_pm_prepare(struct device *dev)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	if (adev && (atomic_read(&adev->active_fds) != 0 ||
		     atomic_read(&adev->active_mmaps) != 0))
		return -EBUSY;
	return 0;
}

static int aries_pm_suspend(struct device *dev)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	if (!adev)
		return 0;
	mutex_lock(&adev->dev_lock);
	aries_hw_set_active(adev, true);
	mutex_unlock(&adev->dev_lock);
	aries_pci_hw_suspend(adev);
	return 0;
}

static int aries_pm_resume(struct device *dev)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	if (!adev)
		return 0;
	aries_pci_hw_resume(adev);
	mutex_lock(&adev->dev_lock);
	aries_hw_set_active(adev, atomic_read(&adev->active_fds) != 0 ||
				  atomic_read(&adev->active_mmaps) != 0);
	mutex_unlock(&adev->dev_lock);
	return 0;
}

static const struct dev_pm_ops aries_open_pm_ops = {
	.prepare = aries_pm_prepare,
	.suspend = aries_pm_suspend,
	.resume = aries_pm_resume,
};

static struct pci_driver aries_open_pci_driver = {
	.name = ARIES_OPEN_DRIVER_NAME,
	.id_table = aries_open_pci_ids,
	.probe = aries_open_probe,
	.remove = aries_open_remove,
	.shutdown = aries_open_shutdown,
	.err_handler = &aries_open_err_handlers,
	.driver = {
		.pm = &aries_open_pm_ops,
	},
};

static char *aries_open_devnode(ARIES_OPEN_DEVNODE_DEV *dev, umode_t *mode)
{
	(void)dev;
	if (mode)
		*mode = 0660;
	return NULL;
}

static int __init aries_open_init(void)
{
	dev_t devno;
	int ret;

	aries_class = aries_open_class_create(ARIES_OPEN_DEVICE_NAME);
	if (IS_ERR(aries_class))
		return PTR_ERR(aries_class);
	aries_class->devnode = aries_open_devnode;

	ret = alloc_chrdev_region(&devno, 0, ARIES_OPEN_MINOR_MAX, ARIES_OPEN_DEVICE_NAME);
	if (ret < 0)
		goto err_class;
	aries_major = MAJOR(devno);

	ret = pci_register_driver(&aries_open_pci_driver);
	if (ret < 0)
		goto err_chrdev;

	return 0;

err_chrdev:
	unregister_chrdev_region(devno, ARIES_OPEN_MINOR_MAX);
err_class:
	class_destroy(aries_class);
	return ret;
}

static void __exit aries_open_exit(void)
{
	pci_unregister_driver(&aries_open_pci_driver);
	unregister_chrdev_region(MKDEV(aries_major, 0), ARIES_OPEN_MINOR_MAX);
	class_destroy(aries_class);
	ida_destroy(&aries_minor_ida);
}

module_init(aries_open_init);
module_exit(aries_open_exit);
