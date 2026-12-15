/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Kernel Version Compatibility Helpers
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 */

#ifndef _ARIES_COMPAT_H_
#define _ARIES_COMPAT_H_

#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/highmem.h>
#include <linux/hwmon.h>
#include <linux/io.h>
#include <linux/kobject.h>
#include <linux/mm.h>
#include <linux/pci.h>
#include <linux/scatterlist.h>
#include <linux/swiotlb.h>
#include <linux/version.h>

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0)
#error "aries_open requires Linux 5.15 or newer"
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define aries_open_class_create(name) class_create(name)
#else
#define aries_open_class_create(name) class_create(THIS_MODULE, name)
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 2, 0)
#define ARIES_OPEN_DEVNODE_DEV const struct device
#define ARIES_KOBJ_TYPE_ARG(kt) (kt)
#else
#define ARIES_OPEN_DEVNODE_DEV struct device
#define ARIES_KOBJ_TYPE_ARG(kt) ((struct kobj_type *)(kt))
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
#define ARIES_HWMON_INFO_PTR(info) (info)
#else
#define ARIES_HWMON_INFO_PTR(info) ((const struct hwmon_channel_info **)(info))
#endif

static inline unsigned int aries_open_max_dma_segment(struct pci_dev *pdev)
{
	size_t limit = dma_max_mapping_size(&pdev->dev);

	if (pdev->untrusted && limit == SIZE_MAX)
		limit = (size_t)IO_TLB_SEGSIZE << IO_TLB_SHIFT;

	return (unsigned int)min_t(size_t, limit, UINT_MAX);
}

static inline bool aries_open_pci_online(struct pci_dev *pdev)
{
	if (!pdev)
		return false;
	if (pci_channel_offline(pdev))
		return false;
	return pci_device_is_present(pdev);
}

/*
 * Lockless, hard-IRQ-safe online check for data/control hot paths.
 * Avoids a synchronous PCIe config-space read (pci_device_is_present) on every
 * ioctl, DMA, and IRQ; surprise removal is caught by 0xFFFFFFFF MMIO checks
 * and AER/disconnect state transitions.
 */
static inline bool aries_open_pci_online_fast(struct pci_dev *pdev)
{
	return pdev && !pci_channel_offline(pdev);
}

#endif /* _ARIES_COMPAT_H_ */
