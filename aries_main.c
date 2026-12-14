/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Module Entry & PCI Lifecycle
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-14.
 */

#include <linux/idr.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/pci.h>

#include "aries_compat.h"
#include "aries_open.h"

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Jiyong Youn <01@0101010101.com>");
MODULE_DESCRIPTION("Open Linux PCIe driver for Mobilint ARIES / MLA100 NPU");
MODULE_VERSION("1.15.0-open1");

unsigned int aries_poll_dma_threshold = 65536;
module_param_named(poll_dma_threshold, aries_poll_dma_threshold, uint, 0644);
MODULE_PARM_DESC(poll_dma_threshold,
		 "Max transfer size in bytes using polled DMA fast path (0 disables; default 65536)");

unsigned int aries_msi_vectors_req = 32;
module_param_named(msi_vectors, aries_msi_vectors_req, uint, 0444);
MODULE_PARM_DESC(msi_vectors,
		 "Requested MSI/MSI-X vector count (1..32, auto-falls back to 1; default 32)");

static int aries_major;
static struct class *aries_class;
static DEFINE_IDA(aries_minor_ida);

static const struct pci_device_id aries_open_pci_ids[] = {
	{ PCI_DEVICE(ARIES_PCI_VID_MOBILINT, ARIES_PCI_DID_ARIES) },
	{ PCI_DEVICE(ARIES_PCI_VID_PLDA, ARIES_PCI_DID_PLDA) },
	{ 0 }
};
MODULE_DEVICE_TABLE(pci, aries_open_pci_ids);

static int aries_open_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct aries_open_dev *adev;
	int minor, ret;

	dev_info(&pdev->dev, "probing Mobilint ARIES PCIe device %04x:%04x\n",
		 id->vendor, id->device);

	minor = ida_alloc_range(&aries_minor_ida, 0, ARIES_OPEN_MINOR_MAX - 1, GFP_KERNEL);
	if (minor < 0)
		return minor;

	adev = devm_kzalloc(&pdev->dev, sizeof(*adev), GFP_KERNEL);
	if (!adev) {
		ret = -ENOMEM;
		goto err_ida;
	}

	adev->pdev = pdev;
	adev->index = minor;
	atomic_set(&adev->removing, 0);
	atomic_set(&adev->active_fds, 0);
	mutex_init(&adev->dev_lock);
	pci_set_drvdata(pdev, adev);

	aries_dma_init(adev);

	ret = aries_core_init(adev);
	if (ret < 0)
		goto err_lock;

	ret = aries_pci_hw_init(adev);
	if (ret < 0)
		goto err_core;

	ret = aries_mm_init(adev);
	if (ret < 0)
		goto err_pci;

	ret = aries_cdev_setup(adev, aries_major, minor);
	if (ret < 0)
		goto err_mm;

	adev->chardev = device_create(aries_class, &pdev->dev, MKDEV(aries_major, minor),
				      adev, "%s%d", ARIES_OPEN_DEVICE_NAME, minor);
	if (IS_ERR(adev->chardev)) {
		ret = PTR_ERR(adev->chardev);
		adev->chardev = NULL;
		goto err_cdev;
	}

	ret = aries_hwmon_and_sysfs_init(adev);
	if (ret < 0)
		goto err_device;

	return 0;

err_device:
	device_destroy(aries_class, MKDEV(aries_major, minor));
	adev->chardev = NULL;
err_cdev:
	aries_cdev_teardown(adev);
err_mm:
	aries_mm_destroy(adev);
err_pci:
	aries_pci_hw_cleanup(adev);
err_core:
	aries_core_destroy(adev);
err_lock:
	mutex_destroy(&adev->dev_lock);
err_ida:
	ida_free(&aries_minor_ida, minor);
	return ret;
}

static void aries_open_remove(struct pci_dev *pdev)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);
	int minor;

	if (!adev)
		return;

	minor = adev->index;
	atomic_set(&adev->removing, 1);
	wake_up_interruptible_all(&adev->cores.waitq);

	aries_hwmon_and_sysfs_cleanup(adev);
	if (adev->chardev) {
		device_destroy(aries_class, MKDEV(aries_major, minor));
		adev->chardev = NULL;
	}
	aries_cdev_teardown(adev);
	aries_mm_destroy(adev);
	aries_pci_hw_cleanup(adev);
	aries_core_destroy(adev);
	mutex_destroy(&adev->dev_lock);
	ida_free(&aries_minor_ida, minor);
}

static pci_ers_result_t aries_err_detected(struct pci_dev *pdev, pci_channel_state_t state)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	dev_warn(&pdev->dev, "PCIe channel error detected (state=%d)\n", state);
	if (adev) {
		atomic_set(&adev->removing, 1);
		wake_up_interruptible_all(&adev->cores.waitq);
	}
	if (state == pci_channel_io_perm_failure)
		return PCI_ERS_RESULT_DISCONNECT;

	pci_disable_device(pdev);
	return PCI_ERS_RESULT_NEED_RESET;
}

static pci_ers_result_t aries_slot_reset(struct pci_dev *pdev)
{
	if (pci_enable_device(pdev))
		return PCI_ERS_RESULT_DISCONNECT;
	pci_set_master(pdev);
	return PCI_ERS_RESULT_RECOVERED;
}

static void aries_err_resume(struct pci_dev *pdev)
{
	struct aries_open_dev *adev = pci_get_drvdata(pdev);

	if (adev) {
		aries_pci_hw_resume(adev);
		atomic_set(&adev->removing, 0);
	}
}

static const struct pci_error_handlers aries_open_err_handlers = {
	.error_detected = aries_err_detected,
	.slot_reset = aries_slot_reset,
	.resume = aries_err_resume,
};

static int aries_pm_prepare(struct device *dev)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	if (adev && atomic_read(&adev->active_fds) != 0)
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
	aries_hw_set_active(adev, atomic_read(&adev->active_fds) != 0);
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
