/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - PCIe, MMIO, IRQ, and Telemetry
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-16.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/pci.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "aries_compat.h"
#include "aries_open.h"

/* Only enable handled interrupt sources: DMA done [3:0], DMA err [11:8], NPU done [24] */
#define ARIES_IMASK_HOST_DMA            (GENMASK(3, 0) | GENMASK(11, 8))
#define ARIES_IMASK_HOST_ACTIVE         (ARIES_IMASK_HOST_DMA | BIT(24))
#define ARIES_INVALID_MMIO_VAL          0xFFFFFFFFU
#define ARIES_IRQ_HARD_MAIN_BUDGET      8
#define ARIES_IRQ_HARD_TAIL_BUDGET      4
#define ARIES_IRQ_THREAD_BUDGET         32
#define ARIES_IRQ_STORM_MAX_BACKOFF_MS  100U

/* Hardware bitfield decoders for telemetry registers */
union aries_reg_mon_legacy {
	u32 raw;
	struct {
		u32 temp_ne : 8;
		u32 temp_bus : 8;
		u32 fan_duty : 7;
		u32 auto_fan : 1;
		u32 fan_level_idx : 3;
		u32 fan_level_set : 1;
		u32 pmic_extra : 2;
		u32 zero_fan_mode : 1;
		u32 zero_fan_support : 1;
	};
};

union aries_reg_mon_ctrl {
	u32 raw;
	struct {
		u32 value : 16;
		u32 rsv0 : 7;
		u32 auto_fan : 1;
		u32 rsv1 : 6;
		u32 zero_fan_mode : 1;
		u32 zero_fan_support : 1;
	};
};

union aries_reg_mon_ctrl2 {
	u32 raw;
	struct {
		u32 pmic_extra : 2;
		u32 rsv0 : 29;
		u32 monitor_disable : 1;
	};
};

union aries_reg_mon_status {
	u32 raw;
	struct {
		u32 temp_mem : 8;
		u32 temp_pcie : 8;
		u32 temp_ne : 8;
		u32 temp_bus : 8;
	};
};

union aries_reg_mon_status2 {
	u32 raw;
	struct {
		u32 fan_duty : 7;
		u32 fan_enabled : 1;
		u32 throttle_level : 2;
		u32 chip_id : 2;
		u32 rsv0 : 12;
		u32 temp_misc : 8;
	};
};

union aries_reg_pmic {
	u32 w[2];
	struct {
		u16 power_raw;
		u16 voltage_raw;
		u16 current_raw;
		u16 mfg_id;
	};
};

bool aries_open_confirm_online(struct aries_open_dev *adev)
{
	if (!adev || !adev->pdev || atomic_read(&adev->removing) || atomic_read(&adev->hw_gone))
		return false;
	if (!pci_dev_is_disconnected(adev->pdev)) {
		/*
		 * Recoverable AER/DPC freeze marks the channel offline without
		 * permanent disconnect; return false without latching hw_gone or
		 * logging a misleading unplug error.
		 */
		if (pci_channel_offline(adev->pdev))
			return false;
		if (pci_device_is_present(adev->pdev))
			return true;
	}
	if (atomic_xchg(&adev->hw_gone, 1) == 0) {
		dev_err(&adev->pdev->dev,
			"PCIe device no longer present; latching hw_gone\n");
		aries_core_wake_all(adev);
		aries_dma_wake_all(adev);
	}
	return false;
}

void aries_pci_rearm_imask(struct aries_open_dev *adev)
{
	unsigned long flags;

	if (!aries_open_dev_online_fast(adev) || atomic_read(&adev->suspended) ||
	    !aries_open_pci_online(adev->pdev))
		return;

	spin_lock_irqsave(&adev->imask_lock, flags);
	if (adev->bar_dma &&
	    !atomic_read(&adev->removing) &&
	    !atomic_read(&adev->hw_gone) &&
	    !atomic_read(&adev->suspended) &&
	    !pci_channel_offline(adev->pdev) &&
	    !atomic_read(&adev->irq_thread_active)) {
		u32 mask = adev->imask_saved ? adev->imask_saved : ARIES_IMASK_HOST_ACTIVE;

		/* 0 -> readback -> mask generates a fresh 0->1 MSI edge for pending sources */
		iowrite32(0x0, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
		(void)ioread32(adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
		iowrite32(mask, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
	}
	spin_unlock_irqrestore(&adev->imask_lock, flags);
}

u32 aries_breg_read(struct aries_open_dev *adev, enum aries_bridge_reg reg)
{
	if (!adev->bar_dma || atomic_read(&adev->removing) || atomic_read(&adev->hw_gone))
		return ARIES_INVALID_MMIO_VAL;
	return ioread32(adev->bar_dma + ((size_t)reg * 4));
}

void aries_breg_write(struct aries_open_dev *adev, u32 val, enum aries_bridge_reg reg)
{
	if (!adev->bar_dma || atomic_read(&adev->removing) || atomic_read(&adev->hw_gone))
		return;
	iowrite32(val, adev->bar_dma + ((size_t)reg * 4));
}

u32 aries_dreg_read(struct aries_open_dev *adev, enum aries_dma_chan chan, enum aries_dma_reg reg)
{
	size_t idx = (size_t)ARIES_BREG_DMA_BASE + (size_t)chan * 16 + (size_t)reg;

	if (!adev->bar_dma || atomic_read(&adev->removing) || atomic_read(&adev->hw_gone))
		return ARIES_INVALID_MMIO_VAL;
	return ioread32(adev->bar_dma + idx * 4);
}

void aries_dreg_write(struct aries_open_dev *adev, u32 val, enum aries_dma_chan chan,
		      enum aries_dma_reg reg)
{
	size_t idx = (size_t)ARIES_BREG_DMA_BASE + (size_t)chan * 16 + (size_t)reg;

	if (!adev->bar_dma || atomic_read(&adev->removing) || atomic_read(&adev->hw_gone))
		return;
	iowrite32(val, adev->bar_dma + idx * 4);
}

u32 aries_npu_read32(struct aries_open_dev *adev, u64 phys_off)
{
	u32 val;

	if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) || (phys_off & 3ULL))
		return ARIES_INVALID_MMIO_VAL;

	if (phys_off >= ARIES_NPU_REG_START &&
	    phys_off <= ARIES_NPU_REG_END - sizeof(u32)) {
		u64 bar_off = (phys_off - ARIES_NPU_REG_START) + ARIES_NPU_REG_BAR_OFF;

		if (!adev->bar_reg)
			return ARIES_INVALID_MMIO_VAL;
		val = ioread32(adev->bar_reg + bar_off);
	} else if (phys_off >= ARIES_SYS_REG_START &&
		   phys_off <= ARIES_SYS_REG_END - sizeof(u32)) {
		u64 bar_off = (phys_off - ARIES_SYS_REG_START) + ARIES_SYS_REG_BAR_OFF;

		if (!adev->bar_reg)
			return ARIES_INVALID_MMIO_VAL;
		val = ioread32(adev->bar_reg + bar_off);
	} else if (phys_off >= ARIES_INTERNAL_START &&
		   phys_off <= ARIES_INTERNAL_END - sizeof(u32)) {
		u64 bar_off = (phys_off - ARIES_INTERNAL_START) + ARIES_INTERNAL_BAR_OFF;

		if (!adev->bar_internal)
			return ARIES_INVALID_MMIO_VAL;
		val = ioread32(adev->bar_internal + bar_off);
	} else {
		return 0xDEADC0DEU;
	}

	return val;
}

void aries_npu_write32(struct aries_open_dev *adev, u32 val, u64 phys_off)
{
	if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) || (phys_off & 3ULL))
		return;

	if (phys_off >= ARIES_NPU_REG_START &&
	    phys_off <= ARIES_NPU_REG_END - sizeof(u32)) {
		u64 bar_off = (phys_off - ARIES_NPU_REG_START) + ARIES_NPU_REG_BAR_OFF;

		if (adev->bar_reg)
			iowrite32(val, adev->bar_reg + bar_off);
	} else if (phys_off >= ARIES_SYS_REG_START &&
		   phys_off <= ARIES_SYS_REG_END - sizeof(u32)) {
		u64 bar_off = (phys_off - ARIES_SYS_REG_START) + ARIES_SYS_REG_BAR_OFF;

		if (adev->bar_reg)
			iowrite32(val, adev->bar_reg + bar_off);
	} else if (phys_off >= ARIES_INTERNAL_START &&
		   phys_off <= ARIES_INTERNAL_END - sizeof(u32)) {
		u64 bar_off = (phys_off - ARIES_INTERNAL_START) + ARIES_INTERNAL_BAR_OFF;

		if (adev->bar_internal)
			iowrite32(val, adev->bar_internal + bar_off);
	}
}

u32 aries_core_read_status(struct aries_open_dev *adev, int cluster, int hw_core)
{
	u64 addr = ARIES_NPU_REG_START + (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;

	return aries_npu_read32(adev, addr);
}

u32 aries_core_read_control(struct aries_open_dev *adev, int cluster, int hw_core)
{
	u64 addr = ARIES_CORE_REG_CONTROL_BASE + (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;

	return aries_npu_read32(adev, addr);
}

void aries_core_write_control(struct aries_open_dev *adev, int cluster, int hw_core, u32 val)
{
	u64 addr = ARIES_CORE_REG_CONTROL_BASE + (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;

	aries_npu_write32(adev, val, addr);
}

void aries_core_write_cmd_in(struct aries_open_dev *adev, int cluster, int hw_core, u32 val)
{
	u64 addr = ARIES_CORE_REG_CMD_IN_BASE + (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;

	aries_npu_write32(adev, val, addr);
}

/*
 * Launch-phase core MMIO helpers called under io_sem read lock: ignore
 * transient removing flips so a ~3-4 us multi-phase pulse never stops
 * halfway in 0x08/0x01, while still gating on hw_gone and pci_channel_offline.
 */
static inline u64 aries_core_bar_off(u64 reg_base, int cluster, int hw_core)
{
	return (reg_base - ARIES_NPU_REG_START) + ARIES_NPU_REG_BAR_OFF +
	       (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;
}

u32 aries_core_read_control_launch(struct aries_open_dev *adev, int cluster, int hw_core)
{
	if (!adev->bar_reg || atomic_read(&adev->hw_gone) || pci_channel_offline(adev->pdev))
		return ARIES_INVALID_MMIO_VAL;
	return ioread32(adev->bar_reg +
			aries_core_bar_off(ARIES_CORE_REG_CONTROL_BASE, cluster, hw_core));
}

void aries_core_write_control_launch(struct aries_open_dev *adev, int cluster, int hw_core, u32 val)
{
	if (!adev->bar_reg || atomic_read(&adev->hw_gone) || pci_channel_offline(adev->pdev))
		return;
	iowrite32(val, adev->bar_reg +
		  aries_core_bar_off(ARIES_CORE_REG_CONTROL_BASE, cluster, hw_core));
}

void aries_core_write_cmd_in_launch(struct aries_open_dev *adev, int cluster, int hw_core, u32 val)
{
	if (!adev->bar_reg || atomic_read(&adev->hw_gone) || pci_channel_offline(adev->pdev))
		return;
	iowrite32(val, adev->bar_reg +
		  aries_core_bar_off(ARIES_CORE_REG_CMD_IN_BASE, cluster, hw_core));
}

void aries_core_write_dbg_cfg(struct aries_open_dev *adev, int cluster, int hw_core, u32 val)
{
	u64 addr = ARIES_CORE_REG_DBG_CFG_BASE + (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;

	aries_npu_write32(adev, val, addr);
}

u32 aries_core_read_dbg_dep(struct aries_open_dev *adev, int idx, int cluster, int hw_core)
{
	u64 addr = ARIES_CORE_REG_DBG_DEP_BASE + (u64)idx * 4ULL +
		   (u64)cluster * 0x1000ULL + (u64)hw_core * 0x100ULL;

	return aries_npu_read32(adev, addr);
}

u32 aries_cluster_read_irq(struct aries_open_dev *adev, int cluster)
{
	u64 addr = ARIES_CLUSTER_REG_IRQ_BASE + (u64)cluster * 0x1000ULL;

	return aries_npu_read32(adev, addr);
}

void aries_cluster_write_irq(struct aries_open_dev *adev, int cluster, u32 val)
{
	u64 addr = ARIES_CLUSTER_REG_IRQ_BASE + (u64)cluster * 0x1000ULL;

	aries_npu_write32(adev, val, addr);
}

static void aries_set_zero_fan(struct aries_open_dev *adev, bool enable)
{
	union aries_reg_mon_ctrl reg;
	int i;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return;

	reg.raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL);
	if (reg.raw == ARIES_INVALID_MMIO_VAL)
		return;

	if (reg.zero_fan_support && reg.zero_fan_mode != (u32)enable) {
		reg.zero_fan_support = 0;
		reg.zero_fan_mode = enable ? 1U : 0U;
		aries_npu_write32(adev, reg.raw, ARIES_REG_MON_CONTROL);
		for (i = 0; i < 3000; i++) {
			if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
				break;
			msleep(1);
			reg.raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL);
			if (reg.raw == ARIES_INVALID_MMIO_VAL || reg.zero_fan_support)
				break;
		}
	}
}

void aries_hw_set_active(struct aries_open_dev *adev, bool enable)
{
	int i;

	if (!adev || atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return;

	if (enable) {
		aries_npu_write32(adev, 0x0, ARIES_REG_CLK_GATE_SUB);
		aries_npu_write32(adev, 0x0, ARIES_REG_CLK_GATE_TOP);
		/* Flush posted write and wait briefly for PLL ramp out of idle gating */
		(void)aries_npu_read32(adev, ARIES_REG_CLK_GATE_TOP);
		for (i = 0; i < 20; i++) {
			int clk = aries_tel_clock_npu(adev);

			if (clk < 0 || clk > 100000000)
				break;
			msleep(1);
		}
		aries_set_zero_fan(adev, false);
	} else {
		aries_set_zero_fan(adev, true);
		aries_npu_write32(adev, 0x1, ARIES_REG_CLK_GATE_TOP);
		aries_npu_write32(adev, 0xC, ARIES_REG_CLK_GATE_SUB);
		(void)aries_npu_read32(adev, ARIES_REG_CLK_GATE_SUB);
	}
}

/* Telemetry decoders */
static bool fw_at_least(struct aries_open_dev *adev, u16 major, u16 minor)
{
	u32 ver = aries_tel_fw_version(adev);
	u32 target = ((u32)major << 16) | (u32)minor;

	return ver != 0 && ver != ARIES_INVALID_MMIO_VAL && ver >= target;
}

static bool fw_is_pre_1_2_4(struct aries_open_dev *adev)
{
	u32 ver = aries_tel_fw_version(adev);
	u32 crc = aries_tel_fw_crc(adev);
	u32 patch = ((crc >> 16) == 0xCCCCU) ? (crc & 0xFFFFU) : 0U;

	if (ver == ARIES_INVALID_MMIO_VAL)
		return false;
	return (ver < 0x00010002U) || (ver == 0x00010002U && patch < 4U);
}

u32 aries_tel_fw_version(struct aries_open_dev *adev)
{
	return aries_npu_read32(adev, ARIES_REG_FW_VERSION);
}

u32 aries_tel_fw_crc(struct aries_open_dev *adev)
{
	return aries_npu_read32(adev, ARIES_REG_FW_CRC);
}

int aries_tel_clock_npu(struct aries_open_dev *adev)
{
	u32 val = aries_npu_read32(adev, ARIES_REG_CLOCK_NPU);

	return (val == ARIES_INVALID_MMIO_VAL) ? -ENODEV : (int)val;
}

int aries_tel_clock_noc(struct aries_open_dev *adev)
{
	u32 val = aries_npu_read32(adev, ARIES_REG_CLOCK_NOC);

	return (val == ARIES_INVALID_MMIO_VAL) ? -ENODEV : (int)val;
}

int aries_tel_temp_bus(struct aries_open_dev *adev)
{
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	if (adev->fw_pre_1_2_4) {
		union aries_reg_mon_legacy r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL) };

		return (s8)r.temp_bus;
	} else {
		union aries_reg_mon_status r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS) };

		return (s8)r.temp_bus;
	}
}

int aries_tel_temp_ne(struct aries_open_dev *adev)
{
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	if (adev->fw_pre_1_2_4) {
		union aries_reg_mon_legacy r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL) };

		return (s8)r.temp_ne;
	} else {
		union aries_reg_mon_status r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS) };

		return (s8)r.temp_ne;
	}
}

int aries_tel_temp_mem(struct aries_open_dev *adev)
{
	union aries_reg_mon_status r;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS);
	return (s8)r.temp_mem;
}

int aries_tel_temp_pcie(struct aries_open_dev *adev)
{
	union aries_reg_mon_status r;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS);
	return (s8)r.temp_pcie;
}

int aries_tel_temp_misc(struct aries_open_dev *adev)
{
	union aries_reg_mon_status2 r;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS2);
	return (s8)r.temp_misc;
}

int aries_tel_fan_duty(struct aries_open_dev *adev)
{
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	if (adev->fw_pre_1_2_4) {
		union aries_reg_mon_legacy r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL) };

		return (int)r.fan_duty;
	} else {
		union aries_reg_mon_status2 r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS2) };

		return r.fan_enabled ? (int)r.fan_duty : 0;
	}
}

int aries_tel_chip_id(struct aries_open_dev *adev)
{
	union aries_reg_mon_status2 r;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS2);
	return (int)r.chip_id;
}

int aries_tel_set_extra_pmic(struct aries_open_dev *adev, int pmic_id)
{
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	if (adev->fw_pre_1_2_4) {
		union aries_reg_mon_legacy r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL) };

		r.pmic_extra = (u32)pmic_id & 0x3U;
		aries_npu_write32(adev, r.raw, ARIES_REG_MON_CONTROL);
	} else {
		union aries_reg_mon_ctrl2 r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL2) };

		r.pmic_extra = (u32)pmic_id & 0x3U;
		aries_npu_write32(adev, r.raw, ARIES_REG_MON_CONTROL2);
	}
	return 0;
}

int aries_tel_get_extra_pmic(struct aries_open_dev *adev)
{
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	if (adev->fw_pre_1_2_4) {
		union aries_reg_mon_legacy r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL) };

		return (int)r.pmic_extra;
	} else {
		union aries_reg_mon_ctrl2 r = { .raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL2) };

		return (int)r.pmic_extra;
	}
}

int aries_tel_power(struct aries_open_dev *adev, enum aries_power_metric metric, bool extra)
{
	union aries_reg_pmic reg;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	reg.w[0] = aries_npu_read32(adev, extra ? ARIES_REG_POWER_EXTRA_0 : ARIES_REG_POWER_TOTAL_0);
	reg.w[1] = aries_npu_read32(adev, extra ? ARIES_REG_POWER_EXTRA_1 : ARIES_REG_POWER_TOTAL_1);

	if (!fw_at_least(adev, 1, 1))
		return 0;

	switch (reg.mfg_id) {
	case 0x5449: /* INA226 rev A */
		switch (metric) {
		case ARIES_PWR_MW: return (int)((u32)reg.power_raw * 25U);
		case ARIES_PWR_MV: return (int)(((u32)reg.voltage_raw * 125U) / 100U);
		case ARIES_PWR_MA: return (int)reg.current_raw;
		}
		break;
	case 0x2586: /* MP2886 */
		switch (metric) {
		case ARIES_PWR_MW: return (int)((u32)reg.power_raw * 500U);
		case ARIES_PWR_MV: return (int)reg.voltage_raw;
		case ARIES_PWR_MA: return (int)((u32)reg.current_raw * 250U);
		}
		break;
	case 0x2260: /* INA226 rev B */
		switch (metric) {
		case ARIES_PWR_MW:
			return (int)(((u64)reg.voltage_raw * (u64)reg.current_raw * 4595ULL) /
				     10000000ULL);
		case ARIES_PWR_MV: return (int)(((u32)reg.voltage_raw * 125U) / 100U);
		case ARIES_PWR_MA: return (int)(((u32)reg.current_raw * 3676U) / 10000U);
		}
		break;
	case 0xA480: /* INA234 */
		switch (metric) {
		case ARIES_PWR_MW:
			return (int)(((u64)(reg.voltage_raw >> 4) * (u64)(reg.current_raw >> 4) *
				      15058ULL) / 100000ULL);
		case ARIES_PWR_MV: return (int)(((u32)(reg.voltage_raw >> 4) * 256U) / 10U);
		case ARIES_PWR_MA: return (int)(((u32)(reg.current_raw >> 4) * 5882U) / 1000U);
		}
		break;
	case 0x49D2: /* ISL68220 */
		switch (metric) {
		case ARIES_PWR_MW:
			return (int)(((u64)reg.voltage_raw * (u64)reg.current_raw) / 10ULL);
		case ARIES_PWR_MV: return (int)reg.voltage_raw;
		case ARIES_PWR_MA: return (int)((u32)reg.current_raw * 100U);
		}
		break;
	case 0x546E: { /* TPS546E25 Linear11 current (s64 to avoid signed shift UB) */
		s64 mant = (s64)(reg.current_raw & 0x07FFU);
		s32 exp = (s32)((reg.current_raw >> 11) & 0x1FU);
		s64 ma;

		if (mant & 0x0400LL)
			mant |= ~0x07FFLL;
		if (exp & 0x0010)
			exp |= ~0x001F;

		ma = mant * 1000LL;
		if (exp < 0)
			ma >>= (-exp);
		else if (exp < 16)
			ma <<= exp;

		switch (metric) {
		case ARIES_PWR_MW: return (int)(((s64)reg.voltage_raw * ma) / 1000LL);
		case ARIES_PWR_MV: return (int)reg.voltage_raw;
		case ARIES_PWR_MA: return (int)ma;
		}
		break;
	}
	default:
		break;
	}

	return 0;
}

/* Hybrid hard-IRQ fast path + threaded storm guard (1-vector MSI and 32-vector MSI/MSI-X) */
static irqreturn_t aries_irq_single(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	irqreturn_t ret = IRQ_NONE;
	unsigned long flags;
	bool mmio_dead = false;
	u32 status;
	int loops;

	(void)irq;
	if (!aries_open_dev_online_fast(adev) || atomic_read(&adev->suspended) ||
	    atomic_read(&adev->irq_thread_active))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status == ARIES_INVALID_MMIO_VAL || !(status & ARIES_IMASK_HOST_ACTIVE))
		return IRQ_NONE;

	aries_breg_write(adev, 0, ARIES_BREG_IMASK_HOST);

	for (loops = 0; loops < ARIES_IRQ_HARD_MAIN_BUDGET; loops++) {
		status &= ARIES_IMASK_HOST_ACTIVE;
		if (!status)
			break;

		/* W1C only handled interrupt bits */
		aries_breg_write(adev, status, ARIES_BREG_ISTATUS_HOST);

		if (status & ARIES_IMASK_HOST_DMA)
			aries_dma_irq_notify(adev, status);
		if (status & BIT(24))
			aries_core_irq_notify(adev);
		ret = IRQ_HANDLED;

		status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
		if (status == ARIES_INVALID_MMIO_VAL) {
			mmio_dead = true;
			break;
		}
	}

	if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) ||
	    atomic_read(&adev->suspended))
		return ret;

	/*
	 * Treat an all-ones read as "stop processing", not "stop re-arming":
	 * a transient completion timeout on a live card must never wedge
	 * IMASK_HOST at 0. A posted write to a gone link is harmless.
	 */
	if (mmio_dead) {
		spin_lock_irqsave(&adev->imask_lock, flags);
		if (!atomic_read(&adev->removing) && !atomic_read(&adev->hw_gone) &&
		    !atomic_read(&adev->suspended) && !atomic_read(&adev->irq_thread_active))
			aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_IMASK_HOST);
		spin_unlock_irqrestore(&adev->imask_lock, flags);
		return ret;
	}

	/* Escalate persistent/storming sources to preemptible IRQ thread with IMASK_HOST=0 */
	if (status & ARIES_IMASK_HOST_ACTIVE) {
		bool wake = false;

		spin_lock_irqsave(&adev->imask_lock, flags);
		if (!atomic_read(&adev->removing) && !atomic_read(&adev->hw_gone) &&
		    !atomic_read(&adev->suspended)) {
			aries_breg_write(adev, 0, ARIES_BREG_IMASK_HOST);
			atomic_set(&adev->irq_thread_active, 1);
			wake = true;
		}
		spin_unlock_irqrestore(&adev->imask_lock, flags);
		return wake ? IRQ_WAKE_THREAD : ret;
	}

	spin_lock_irqsave(&adev->imask_lock, flags);
	if (!atomic_read(&adev->removing) && !atomic_read(&adev->hw_gone) &&
	    !atomic_read(&adev->suspended) && !atomic_read(&adev->irq_thread_active))
		aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_IMASK_HOST);
	spin_unlock_irqrestore(&adev->imask_lock, flags);

	/* Bounded tail drain for edges latched across unmask (also flushes posted W1C) */
	for (loops = 0; loops < ARIES_IRQ_HARD_TAIL_BUDGET; loops++) {
		u32 tail = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);

		if (tail == ARIES_INVALID_MMIO_VAL)
			return ret;
		tail &= ARIES_IMASK_HOST_ACTIVE;
		if (!tail) {
			atomic_set(&adev->irq_storm_count, 0);
			return ret;
		}
		aries_breg_write(adev, tail, ARIES_BREG_ISTATUS_HOST);
		if (tail & ARIES_IMASK_HOST_DMA)
			aries_dma_irq_notify(adev, tail);
		if (tail & BIT(24))
			aries_core_irq_notify(adev);
		ret = IRQ_HANDLED;
	}

	/* Re-read after final tail drain before escalating to avoid false storm wakes */
	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status != ARIES_INVALID_MMIO_VAL && (status & ARIES_IMASK_HOST_ACTIVE) &&
	    !atomic_read(&adev->removing) && !atomic_read(&adev->hw_gone) &&
	    !atomic_read(&adev->suspended)) {
		bool wake = false;

		spin_lock_irqsave(&adev->imask_lock, flags);
		if (!atomic_read(&adev->removing) && !atomic_read(&adev->hw_gone) &&
		    !atomic_read(&adev->suspended)) {
			aries_breg_write(adev, 0, ARIES_BREG_IMASK_HOST);
			atomic_set(&adev->irq_thread_active, 1);
			wake = true;
		}
		spin_unlock_irqrestore(&adev->imask_lock, flags);
		return wake ? IRQ_WAKE_THREAD : ret;
	}

	atomic_set(&adev->irq_storm_count, 0);
	return ret;
}

static irqreturn_t aries_irq_single_thread(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	unsigned long flags;
	bool mmio_dead = false;
	u32 status = 0;
	int loops;

	(void)irq;
	if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) ||
	    atomic_read(&adev->suspended))
		goto out_clear;

	for (loops = 0; loops < ARIES_IRQ_THREAD_BUDGET; loops++) {
		if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) ||
		    atomic_read(&adev->suspended))
			goto out_clear;
		status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
		if (status == ARIES_INVALID_MMIO_VAL) {
			mmio_dead = true;
			break;
		}
		status &= ARIES_IMASK_HOST_ACTIVE;
		if (!status)
			break;

		aries_breg_write(adev, status, ARIES_BREG_ISTATUS_HOST);
		if (status & ARIES_IMASK_HOST_DMA)
			aries_dma_irq_notify(adev, status);
		if (status & BIT(24))
			aries_core_irq_notify(adev);
		cond_resched();
	}

	if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) ||
	    atomic_read(&adev->suspended))
		goto out_clear;

	if (mmio_dead) {
		if (!aries_open_confirm_online(adev))
			goto out_clear;
		goto out_unmask;
	}

	/* Re-read after final drain pass before applying storm backoff */
	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status != ARIES_INVALID_MMIO_VAL && (status & ARIES_IMASK_HOST_ACTIVE)) {
		unsigned int count = (unsigned int)atomic_inc_return(&adev->irq_storm_count);
		unsigned int shift = min_t(unsigned int, count - 1U, 5U);
		unsigned int backoff_ms = min_t(unsigned int, 5U << shift,
						ARIES_IRQ_STORM_MAX_BACKOFF_MS);
		unsigned int rem;

		dev_warn_ratelimited(&adev->pdev->dev,
				     "IRQ storm guard: istatus=0x%08x persists after thread drain (count=%u, backoff=%ums)\n",
				     (u32)(status & ARIES_IMASK_HOST_ACTIVE), count, backoff_ms);
		/* Keep IMASK_HOST masked during preemptible backoff so process recovery can run */
		for (rem = backoff_ms; rem > 0; ) {
			unsigned int step = min(rem, 10U);

			if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) ||
			    atomic_read(&adev->suspended))
				goto out_clear;
			msleep(step);
			rem -= step;
		}
		if (atomic_read(&adev->removing) || atomic_read(&adev->hw_gone) ||
		    atomic_read(&adev->suspended))
			goto out_clear;
		goto out_unmask;
	}

	atomic_set(&adev->irq_storm_count, 0);

out_unmask:
	/*
	 * Release thread ownership and unmask IMASK_HOST atomically under
	 * imask_lock so aries_irq_single() and aries_pci_rearm_imask() cannot
	 * race the 0 -> ACTIVE transition.
	 */
	spin_lock_irqsave(&adev->imask_lock, flags);
	atomic_set(&adev->irq_thread_active, 0);
	if (!atomic_read(&adev->removing) && !atomic_read(&adev->hw_gone) &&
	    !atomic_read(&adev->suspended))
		aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_IMASK_HOST);
	spin_unlock_irqrestore(&adev->imask_lock, flags);
	return IRQ_HANDLED;

out_clear:
	spin_lock_irqsave(&adev->imask_lock, flags);
	atomic_set(&adev->irq_thread_active, 0);
	spin_unlock_irqrestore(&adev->imask_lock, flags);
	return IRQ_HANDLED;
}

static irqreturn_t aries_irq_dma_vec(int irq, void *data)
{
	struct aries_dma_irq_ctx *ictx = data;
	struct aries_open_dev *adev = ictx->adev;
	u32 status;

	(void)irq;
	if (!aries_open_dev_online_fast(adev) || atomic_read(&adev->suspended))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status == ARIES_INVALID_MMIO_VAL)
		return IRQ_NONE;
	status &= ictx->bit_mask;
	if (!status)
		return IRQ_NONE;

	aries_breg_write(adev, status, ARIES_BREG_ISTATUS_HOST);
	aries_dma_irq_notify(adev, status);
	return IRQ_HANDLED;
}

static irqreturn_t aries_irq_npu_vec(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	u32 status;

	(void)irq;
	if (!aries_open_dev_online_fast(adev) || atomic_read(&adev->suspended))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status == ARIES_INVALID_MMIO_VAL || !(status & BIT(24)))
		return IRQ_NONE;

	aries_breg_write(adev, BIT(24), ARIES_BREG_ISTATUS_HOST);
	aries_core_irq_notify(adev);
	return IRQ_HANDLED;
}

static bool parse_hex_token(const char **cursor, u16 *out)
{
	bool seen = false;
	u16 val = 0;

	while (**cursor) {
		char c = **cursor;

		if (c >= '0' && c <= '9') {
			val = (u16)((val << 4) | (u16)(c - '0'));
			seen = true;
		} else if (c >= 'a' && c <= 'f') {
			val = (u16)((val << 4) | (u16)(c - 'a' + 10));
			seen = true;
		} else if (c >= 'A' && c <= 'F') {
			val = (u16)((val << 4) | (u16)(c - 'A' + 10));
			seen = true;
		} else if (seen) {
			break;
		}
		(*cursor)++;
	}

	*out = val;
	return seen;
}

static void populate_driver_info(struct aries_open_dev *adev)
{
	struct pci_dev *pdev = adev->pdev;
	struct aries_driver_info *info = &adev->info;
	u32 patch_reg;
	u8 rev_id = 0;
	int exp_cap;
	const char *slot_str;
	int i;

	pci_read_config_word(pdev, PCI_VENDOR_ID, &info->card.main.vid);
	pci_read_config_word(pdev, PCI_DEVICE_ID, &info->card.main.did);
	pci_read_config_word(pdev, PCI_SUBSYSTEM_VENDOR_ID, &info->card.sub.vid);
	pci_read_config_word(pdev, PCI_SUBSYSTEM_ID, &info->card.sub.did);

	patch_reg = aries_tel_fw_crc(adev);
	if ((patch_reg & 0xFFFF0000U) == 0xCCCC0000U) {
		info->card.version_patch = patch_reg & 0x7FFFU;
		info->card.version_patch_en = 1;
	}
	info->card.device_id = (u32)(adev->index & 0xFF);

	exp_cap = pci_find_capability(pdev, PCI_CAP_ID_EXP);
	if (exp_cap) {
		u16 lnksta = 0;

		pci_read_config_word(pdev, exp_cap + PCI_EXP_LNKSTA, &lnksta);
		info->pcie.gen = lnksta & 0xFU;
		info->pcie.lanes = (lnksta >> 4) & 0x3FU;
		info->pcie.en = 1;
	}

	pci_read_config_byte(pdev, PCI_REVISION_ID, &rev_id);
	info->pcie.rev = rev_id;
	pci_read_config_dword(pdev, PCI_CLASS_REVISION, &info->pcie.class_code.m);

	info->driver.version.major = ARIES_DRIVER_VERSION_MAJOR;
	info->driver.version.minor = ARIES_DRIVER_VERSION_MINOR;
	info->driver.version.patch = ARIES_DRIVER_VERSION_PATCH;
	info->driver.version.revision = ARIES_DRIVER_VERSION_REV;
	info->driver.matched_firmware_revision = ARIES_OPEN_FW_REV;
#ifdef ARIES_OPEN_GIT_COMMIT_ID
	info->driver.git_commit_id = ARIES_OPEN_GIT_COMMIT_ID;
#else
	info->driver.git_commit_id = 0;
#endif

	if (pdev->slot) {
		slot_str = pci_slot_name(pdev->slot);
		info->slot.type = 1;
	} else {
		slot_str = pci_name(pdev);
		info->slot.type = 2;
	}

	info->slot.size = 0;
	for (i = 0; i < 7 && slot_str; i++) {
		u16 num = 0;

		if (!parse_hex_token(&slot_str, &num))
			break;
		info->slot.id[i] = num;
		info->slot.size++;
	}
}

static void release_requested_irqs(struct aries_open_dev *adev)
{
	int v;

	for (v = 0; v < 32; v++) {
		if (adev->irq_requested[v]) {
			void *cookie = (adev->irq_vectors >= 32 && v != 24) ?
				       (void *)&adev->dma_irq_ctxs[v] : (void *)adev;

			pci_free_irq(adev->pdev, (unsigned int)v, cookie);
			adev->irq_requested[v] = false;
			adev->irq_disabled[v] = false;
		}
	}
}

void aries_pci_sync_irqs(struct aries_open_dev *adev)
{
	int v;

	for (v = 0; v < 32; v++) {
		if (adev->irq_requested[v])
			synchronize_irq(pci_irq_vector(adev->pdev, (unsigned int)v));
	}
}

static void disable_requested_irqs(struct aries_open_dev *adev)
{
	int v;

	if (!adev->pdev->msi_enabled && !adev->pdev->msix_enabled) {
		/* Never disable_irq() a shared legacy INTx line; mask + sync instead */
		if (adev->bar_dma && aries_open_pci_online(adev->pdev))
			iowrite32(0x0, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
		aries_pci_sync_irqs(adev);
		return;
	}

	for (v = 0; v < 32; v++) {
		if (adev->irq_requested[v] && !adev->irq_disabled[v]) {
			disable_irq(pci_irq_vector(adev->pdev, (unsigned int)v));
			adev->irq_disabled[v] = true;
		}
	}
}

static void enable_requested_irqs(struct aries_open_dev *adev)
{
	int v;

	for (v = 0; v < 32; v++) {
		if (adev->irq_requested[v] && adev->irq_disabled[v]) {
			adev->irq_disabled[v] = false;
			enable_irq(pci_irq_vector(adev->pdev, (unsigned int)v));
		}
	}
}

static void unmap_and_release_bars(struct aries_open_dev *adev)
{
	struct pci_dev *pdev = adev->pdev;

	if (adev->bar_internal) {
		iounmap(adev->bar_internal);
		adev->bar_internal = NULL;
	}
	if (adev->bar_reg) {
		pci_iounmap(pdev, adev->bar_reg);
		adev->bar_reg = NULL;
	}
	if (adev->bar_dma) {
		pci_iounmap(pdev, adev->bar_dma);
		adev->bar_dma = NULL;
	}

	if (adev->bars_requested[ARIES_BAR_INTERNAL]) {
		pci_release_region(pdev, ARIES_BAR_INTERNAL);
		adev->bars_requested[ARIES_BAR_INTERNAL] = false;
	}
	if (adev->bars_requested[ARIES_BAR_REG]) {
		pci_release_region(pdev, ARIES_BAR_REG);
		adev->bars_requested[ARIES_BAR_REG] = false;
	}
	if (adev->bars_requested[ARIES_BAR_DMA]) {
		pci_release_region(pdev, ARIES_BAR_DMA);
		adev->bars_requested[ARIES_BAR_DMA] = false;
	}
}

static int validate_bar(struct pci_dev *pdev, int bar, resource_size_t min_len)
{
	if (!(pci_resource_flags(pdev, bar) & IORESOURCE_MEM)) {
		dev_err(&pdev->dev, "BAR%d is not IORESOURCE_MEM\n", bar);
		return -ENODEV;
	}
	if (pci_resource_len(pdev, bar) < min_len) {
		dev_err(&pdev->dev, "BAR%d length 0x%llx < required 0x%llx\n",
			bar, (unsigned long long)pci_resource_len(pdev, bar),
			(unsigned long long)min_len);
		return -ENODEV;
	}
	return 0;
}

int aries_pci_hw_init(struct aries_open_dev *adev)
{
	struct pci_dev *pdev = adev->pdev;
	unsigned int max_vecs;
	int ret, v;

	ret = validate_bar(pdev, ARIES_BAR_DMA, ARIES_BAR0_MIN_LEN);
	if (ret < 0)
		return ret;
	ret = validate_bar(pdev, ARIES_BAR_REG, ARIES_BAR2_MIN_LEN);
	if (ret < 0)
		return ret;
	ret = validate_bar(pdev, ARIES_BAR_INTERNAL, ARIES_BAR4_MIN_LEN);
	if (ret < 0)
		return ret;

	ret = pci_enable_device(pdev);
	if (ret < 0) {
		dev_err(&pdev->dev, "pci_enable_device failed: %d\n", ret);
		return ret;
	}
	adev->pci_enabled = true;

	ret = pci_request_region(pdev, ARIES_BAR_DMA, ARIES_OPEN_DRIVER_NAME);
	if (ret < 0)
		goto err_disable;
	adev->bars_requested[ARIES_BAR_DMA] = true;

	ret = pci_request_region(pdev, ARIES_BAR_REG, ARIES_OPEN_DRIVER_NAME);
	if (ret < 0)
		goto err_bars;
	adev->bars_requested[ARIES_BAR_REG] = true;

	ret = pci_request_region(pdev, ARIES_BAR_INTERNAL, ARIES_OPEN_DRIVER_NAME);
	if (ret < 0)
		goto err_bars;
	adev->bars_requested[ARIES_BAR_INTERNAL] = true;

	adev->bar_dma = pci_iomap(pdev, ARIES_BAR_DMA, 0);
	if (!adev->bar_dma) {
		ret = -ENOMEM;
		dev_err(&pdev->dev, "failed to map BAR0\n");
		goto err_bars;
	}

	adev->bar_reg = pci_iomap(pdev, ARIES_BAR_REG, 0);
	if (!adev->bar_reg) {
		ret = -ENOMEM;
		dev_err(&pdev->dev, "failed to map BAR2\n");
		goto err_bars;
	}

	/* Map BAR4 write-combining so userspace WC mappings match x86 PAT */
	adev->bar_internal = ioremap_wc(pci_resource_start(pdev, ARIES_BAR_INTERNAL),
					pci_resource_len(pdev, ARIES_BAR_INTERNAL));
	if (!adev->bar_internal) {
		ret = -ENOMEM;
		dev_err(&pdev->dev, "failed to WC-map BAR4\n");
		goto err_bars;
	}

	/* Quiesce any leftover DMA and mask/clear IRQs BEFORE enabling bus mastering */
	aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
	ret = aries_dma_stop_all(adev);
	if (ret < 0) {
		dev_warn(&pdev->dev,
			 "DMA engine did not quiesce on probe (%d); attempting PCI function reset\n",
			 ret);
		ret = pci_reset_function_locked(pdev);
		if (ret < 0) {
			dev_err(&pdev->dev,
				"pci_reset_function_locked failed (%d); refusing to enable bus mastering\n",
				ret);
			ret = -EIO;
			goto err_bars;
		}
		atomic_set(&adev->dma_dead, 0);
		atomic_set(&adev->dma_quarantined, 0);
		aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
		ret = aries_dma_stop_all(adev);
		if (ret < 0) {
			dev_err(&pdev->dev,
				"DMA engine still active after reset (%d); refusing probe\n",
				ret);
			ret = -EIO;
			goto err_bars;
		}
	}
	aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_ISTATUS_HOST);

	pci_set_master(pdev);
	pci_save_state(pdev);

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret < 0) {
		ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
		if (ret < 0) {
			dev_err(&pdev->dev, "failed to set 64/32-bit DMA mask: %d\n", ret);
			goto err_master;
		}
	}
	adev->dma_max_seg = aries_open_max_dma_segment(pdev);

	max_vecs = clamp_t(unsigned int, aries_msi_vectors_req, 1U, 32U);
	ret = pci_alloc_irq_vectors(pdev, 1, max_vecs, PCI_IRQ_ALL_TYPES);
	if (ret < 1) {
		dev_err(&pdev->dev, "pci_alloc_irq_vectors failed: %d\n", ret);
		goto err_master;
	}
	/* If partial multi-vector MSI (2..31) was granted, re-allocate 1 vector cleanly */
	if (ret > 1 && ret < 32) {
		pci_free_irq_vectors(pdev);
		ret = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_ALL_TYPES);
		if (ret < 1) {
			dev_err(&pdev->dev, "pci_alloc_irq_vectors(1) failed: %d\n", ret);
			goto err_master;
		}
	}
	adev->irq_vectors = ret;

	aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
	aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_ISTATUS_HOST);

	if (adev->irq_vectors >= 32) {
		static const int dma_vecs[] = { 0, 1, 2, 3, 8, 9, 10, 11 };

		for (v = 0; v < (int)ARRAY_SIZE(dma_vecs); v++) {
			int vec = dma_vecs[v];

			adev->dma_irq_ctxs[vec].adev = adev;
			adev->dma_irq_ctxs[vec].bit_mask = BIT(vec);
			ret = pci_request_irq(pdev, (unsigned int)vec, aries_irq_dma_vec, NULL,
					      &adev->dma_irq_ctxs[vec], "aries%d-dma%d",
					      adev->index, vec);
			if (ret < 0)
				goto err_irqs;
			adev->irq_requested[vec] = true;
		}

		ret = pci_request_irq(pdev, 24, aries_irq_npu_vec, NULL, adev,
				      "aries%d-npu", adev->index);
		if (ret < 0)
			goto err_irqs;
		adev->irq_requested[24] = true;
	} else {
		ret = pci_request_irq(pdev, 0, aries_irq_single, aries_irq_single_thread,
				      adev, "aries%d", adev->index);
		if (ret < 0)
			goto err_irqs;
		adev->irq_requested[0] = true;
	}

	/* Capture initial toggle bitmap BEFORE enabling host interrupts */
	{
		unsigned long flags;

		spin_lock_irqsave(&adev->done_lock, flags);
		adev->npu_done_prev = aries_npu_read32(adev, ARIES_REG_NPU_DONE_TOGGLE);
		spin_unlock_irqrestore(&adev->done_lock, flags);
	}
	adev->fw_pre_1_2_4 = fw_is_pre_1_2_4(adev);
	adev->signal_mode = fw_at_least(adev, 0, 12) ? ARIES_SIG_INTERRUPT : ARIES_SIG_POLL;

	aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_IMASK_HOST);
	adev->imask_saved = ARIES_IMASK_HOST_ACTIVE;

	populate_driver_info(adev);

	dev_info(&pdev->dev,
		 "aries%d ready (MSI vectors=%d, poll_dma<=%uB, max_dma=%luMiB, fw_pre_1.2.4=%d)\n",
		 adev->index, adev->irq_vectors, aries_poll_dma_threshold,
		 aries_max_dma_bytes >> 20, adev->fw_pre_1_2_4);
	return 0;

err_irqs:
	release_requested_irqs(adev);
	pci_free_irq_vectors(pdev);
	adev->irq_vectors = 0;
err_master:
	pci_clear_master(pdev);
err_bars:
	unmap_and_release_bars(adev);
err_disable:
	pci_disable_device(pdev);
	adev->pci_enabled = false;
	return ret;
}

void aries_pci_hw_cleanup(struct aries_open_dev *adev)
{
	struct pci_dev *pdev = adev->pdev;

	atomic_set(&adev->removing, 1);

	if (adev->bar_dma && aries_open_pci_online(pdev))
		iowrite32(0x0, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);

	release_requested_irqs(adev);

	/* Re-mask and W1C once zero handlers can race IMASK_HOST */
	if (adev->bar_dma && aries_open_pci_online(pdev)) {
		iowrite32(0x0, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
		iowrite32(ARIES_IMASK_HOST_ACTIVE,
			  adev->bar_dma + (size_t)ARIES_BREG_ISTATUS_HOST * 4);
		aries_dma_stop_all(adev);
	}

	pci_clear_master(pdev);

	if (adev->irq_vectors > 0) {
		pci_free_irq_vectors(pdev);
		adev->irq_vectors = 0;
	}

	/*
	 * If any DMA mapping was quarantined because a channel refused to quiesce,
	 * only allow graveyard release after a confirmed PCI function reset.
	 */
	if (atomic_read(&adev->dma_quarantined) && aries_open_pci_online(pdev) &&
	    !pci_dev_is_disconnected(pdev)) {
		if (pci_reset_function_locked(pdev) == 0)
			adev->dma_reset_verified = true;
		else
			dev_err(&pdev->dev,
				"post-quarantine pci_reset_function_locked failed; quarantined mappings will be leaked\n");
	}

	unmap_and_release_bars(adev);

	if (adev->pci_enabled) {
		pci_disable_device(pdev);
		adev->pci_enabled = false;
	}
}

void aries_pci_hw_suspend(struct aries_open_dev *adev)
{
	unsigned long flags;

	if (!aries_open_dev_online_fast(adev) || !aries_open_pci_online(adev->pdev))
		return;
	adev->imask_saved = ARIES_IMASK_HOST_ACTIVE;

	/*
	 * Gate shared legacy INTx / in-flight IRQ handlers from re-arming
	 * IMASK_HOST before synchronizing and finalizing the suspend mask.
	 */
	spin_lock_irqsave(&adev->imask_lock, flags);
	atomic_set(&adev->suspended, 1);
	aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
	spin_unlock_irqrestore(&adev->imask_lock, flags);

	disable_requested_irqs(adev);

	spin_lock_irqsave(&adev->imask_lock, flags);
	aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
	aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_ISTATUS_HOST);
	spin_unlock_irqrestore(&adev->imask_lock, flags);
}

void aries_pci_hw_resume(struct aries_open_dev *adev)
{
	u32 mask = adev->imask_saved ? adev->imask_saved : ARIES_IMASK_HOST_ACTIVE;
	u32 toggle;
	unsigned long flags;

	if (!adev->bar_dma || !adev->bar_reg || !aries_open_pci_online(adev->pdev)) {
		enable_requested_irqs(adev);
		return;
	}

	/*
	 * Keep interrupts masked and reset IRQ storm/thread state while
	 * removing (AER) or suspended (PM) still gates the hard handler.
	 */
	spin_lock_irqsave(&adev->imask_lock, flags);
	iowrite32(0x0, adev->bar_dma + (size_t)ARIES_BREG_IMASK_HOST * 4);
	iowrite32(ARIES_IMASK_HOST_ACTIVE,
		  adev->bar_dma + (size_t)ARIES_BREG_ISTATUS_HOST * 4);
	atomic_set(&adev->irq_storm_count, 0);
	atomic_set(&adev->irq_thread_active, 0);
	spin_unlock_irqrestore(&adev->imask_lock, flags);

	spin_lock_irqsave(&adev->done_lock, flags);
	toggle = ioread32(adev->bar_reg +
			  (ARIES_REG_NPU_DONE_TOGGLE - ARIES_NPU_REG_START) +
			  ARIES_NPU_REG_BAR_OFF);
	if (toggle != ARIES_INVALID_MMIO_VAL)
		adev->npu_done_prev = toggle;
	atomic_set(&adev->hw_gone, 0);
	atomic_set(&adev->removing, 0);
	spin_unlock_irqrestore(&adev->done_lock, flags);

	spin_lock_irqsave(&adev->imask_lock, flags);
	atomic_set(&adev->suspended, 0);
	if (!atomic_read(&adev->irq_thread_active)) {
		aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_ISTATUS_HOST);
		aries_breg_write(adev, mask, ARIES_BREG_IMASK_HOST);
	}
	spin_unlock_irqrestore(&adev->imask_lock, flags);
	enable_requested_irqs(adev);
}

static void aries_vma_open(struct vm_area_struct *vma)
{
	struct aries_open_dev *adev = vma->vm_private_data;

	if (!adev)
		return;
	atomic_inc(&adev->active_mmaps);
	aries_dev_get(adev);
}

static void aries_vma_close(struct vm_area_struct *vma)
{
	struct aries_open_dev *adev = vma->vm_private_data;

	if (!adev)
		return;
	if (atomic_dec_return(&adev->active_mmaps) == 0) {
		mutex_lock(&adev->dev_lock);
		if (atomic_read(&adev->active_fds) == 0 &&
		    atomic_read(&adev->active_mmaps) == 0 &&
		    !atomic_read(&adev->removing) &&
		    aries_open_pci_online(adev->pdev))
			aries_hw_set_active(adev, false);
		mutex_unlock(&adev->dev_lock);
	}
	aries_dev_put(adev);
}

static const struct vm_operations_struct aries_mmap_vm_ops = {
	.open = aries_vma_open,
	.close = aries_vma_close,
};

static int record_mmap_inode(struct aries_open_dev *adev, struct inode *inode)
{
	struct aries_mmap_inode *entry;
	struct inode *grabbed;

	mutex_lock(&adev->mmap_list_lock);
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev)) {
		mutex_unlock(&adev->mmap_list_lock);
		return -ENODEV;
	}
	list_for_each_entry(entry, &adev->mmap_inodes, node) {
		if (entry->inode == inode) {
			mutex_unlock(&adev->mmap_list_lock);
			return 0;
		}
	}
	entry = kmalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry) {
		mutex_unlock(&adev->mmap_list_lock);
		return -ENOMEM;
	}
	grabbed = igrab(inode);
	if (!grabbed) {
		kfree(entry);
		mutex_unlock(&adev->mmap_list_lock);
		return -ENOENT;
	}
	entry->inode = grabbed;
	list_add_tail(&entry->node, &adev->mmap_inodes);
	mutex_unlock(&adev->mmap_list_lock);
	return 0;
}

void aries_pci_revoke_mmaps(struct aries_open_dev *adev)
{
	struct aries_mmap_inode *entry, *tmp;
	LIST_HEAD(local_list);

	mutex_lock(&adev->mmap_list_lock);
	list_splice_init(&adev->mmap_inodes, &local_list);
	mutex_unlock(&adev->mmap_list_lock);

	list_for_each_entry_safe(entry, tmp, &local_list, node) {
		list_del(&entry->node);
		unmap_mapping_range(entry->inode->i_mapping, 0, 0, 1);
		iput(entry->inode);
		kfree(entry);
	}
}

int aries_pci_mmap_bar(struct aries_open_dev *adev, struct file *filp, struct vm_area_struct *vma)
{
	unsigned long addr = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long end_addr;
	unsigned long bar_off;
	resource_size_t bar_len;
	int bar_idx, ret;
	bool use_wc;
	unsigned long pfn;

	if (!aries_open_confirm_online(adev))
		return -ENODEV;
	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;
	if (size == 0 || addr + size < addr)
		return -EINVAL;
	end_addr = addr + size;

	if (addr >= ARIES_NPU_REG_START && end_addr <= ARIES_NPU_REG_END) {
		bar_idx = ARIES_BAR_REG;
		bar_off = ARIES_NPU_REG_BAR_OFF + (addr - ARIES_NPU_REG_START);
		use_wc = false;
	} else if (addr >= ARIES_INTERNAL_START && end_addr <= ARIES_INTERNAL_END) {
		bar_idx = ARIES_BAR_INTERNAL;
		bar_off = ARIES_INTERNAL_BAR_OFF + (addr - ARIES_INTERNAL_START);
		use_wc = true;
	} else {
		return -EINVAL;
	}

	bar_len = pci_resource_len(adev->pdev, bar_idx);
	if (bar_off + size < bar_off || (resource_size_t)(bar_off + size) > bar_len)
		return -EINVAL;

	ret = record_mmap_inode(adev, file_inode(filp));
	if (ret < 0)
		return ret;

	pfn = (pci_resource_start(adev->pdev, bar_idx) + bar_off) >> PAGE_SHIFT;
	vma->vm_page_prot = use_wc ? pgprot_writecombine(vma->vm_page_prot) :
				     pgprot_noncached(vma->vm_page_prot);

	ret = io_remap_pfn_range(vma, vma->vm_start, pfn, size, vma->vm_page_prot);
	if (ret < 0)
		return ret;

	if (atomic_read(&adev->removing)) {
		zap_vma_ptes(vma, vma->vm_start, size);
		return -ENODEV;
	}

	vma->vm_private_data = adev;
	vma->vm_ops = &aries_mmap_vm_ops;
	atomic_inc(&adev->active_mmaps);
	aries_dev_get(adev);
	return 0;
}

ssize_t aries_pci_bar_rw(struct aries_open_dev *adev, char __user *buf, size_t count,
			 loff_t off, bool write)
{
	u32 val;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (count != sizeof(u32) || off < 0 || (off & 3LL))
		return -EINVAL;

	if (write) {
		if (copy_from_user(&val, buf, sizeof(val)))
			return -EFAULT;
		aries_npu_write32(adev, val, (u64)off);
	} else {
		val = aries_npu_read32(adev, (u64)off);
		if (val == 0xDEADC0DEU)
			return -EINVAL;
		if (copy_to_user(buf, &val, sizeof(val)))
			return -EFAULT;
	}
	return (ssize_t)count;
}
