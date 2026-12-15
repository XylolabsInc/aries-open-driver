/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - PCIe, MMIO, IRQ, and Telemetry
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-15.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/pci.h>
#include <linux/uaccess.h>

#include "aries_compat.h"
#include "aries_open.h"

#define ARIES_IMASK_HOST_ACTIVE  0xFF7FFFFFU
#define ARIES_INVALID_MMIO_VAL   0xFFFFFFFFU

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

u32 aries_breg_read(struct aries_open_dev *adev, enum aries_bridge_reg reg)
{
	if (!adev->bar_dma || !aries_open_pci_online(adev->pdev))
		return ARIES_INVALID_MMIO_VAL;
	return ioread32(adev->bar_dma + ((size_t)reg * 4));
}

void aries_breg_write(struct aries_open_dev *adev, u32 val, enum aries_bridge_reg reg)
{
	if (!adev->bar_dma || !aries_open_pci_online(adev->pdev))
		return;
	iowrite32(val, adev->bar_dma + ((size_t)reg * 4));
}

u32 aries_dreg_read(struct aries_open_dev *adev, enum aries_dma_chan chan, enum aries_dma_reg reg)
{
	size_t idx = (size_t)ARIES_BREG_DMA_BASE + (size_t)chan * 16 + (size_t)reg;

	if (!adev->bar_dma || !aries_open_pci_online(adev->pdev))
		return ARIES_INVALID_MMIO_VAL;
	return ioread32(adev->bar_dma + idx * 4);
}

void aries_dreg_write(struct aries_open_dev *adev, u32 val, enum aries_dma_chan chan,
		      enum aries_dma_reg reg)
{
	size_t idx = (size_t)ARIES_BREG_DMA_BASE + (size_t)chan * 16 + (size_t)reg;

	if (!adev->bar_dma || !aries_open_pci_online(adev->pdev))
		return;
	iowrite32(val, adev->bar_dma + idx * 4);
}

u32 aries_npu_read32(struct aries_open_dev *adev, u64 phys_off)
{
	if (!aries_open_pci_online(adev->pdev))
		return ARIES_INVALID_MMIO_VAL;

	if (phys_off >= ARIES_NPU_REG_START && phys_off < ARIES_NPU_REG_END) {
		u64 bar_off = (phys_off - ARIES_NPU_REG_START) + ARIES_NPU_REG_BAR_OFF;

		return ioread32(adev->bar_reg + bar_off);
	}
	if (phys_off >= ARIES_SYS_REG_START && phys_off < ARIES_SYS_REG_END) {
		u64 bar_off = (phys_off - ARIES_SYS_REG_START) + ARIES_SYS_REG_BAR_OFF;

		return ioread32(adev->bar_reg + bar_off);
	}
	if (phys_off >= ARIES_INTERNAL_START && phys_off < ARIES_INTERNAL_END) {
		u64 bar_off = (phys_off - ARIES_INTERNAL_START) + ARIES_INTERNAL_BAR_OFF;

		return ioread32(adev->bar_internal + bar_off);
	}
	return 0xDEADC0DEU;
}

void aries_npu_write32(struct aries_open_dev *adev, u32 val, u64 phys_off)
{
	if (!aries_open_pci_online(adev->pdev))
		return;

	if (phys_off >= ARIES_NPU_REG_START && phys_off < ARIES_NPU_REG_END) {
		u64 bar_off = (phys_off - ARIES_NPU_REG_START) + ARIES_NPU_REG_BAR_OFF;

		iowrite32(val, adev->bar_reg + bar_off);
	} else if (phys_off >= ARIES_SYS_REG_START && phys_off < ARIES_SYS_REG_END) {
		u64 bar_off = (phys_off - ARIES_SYS_REG_START) + ARIES_SYS_REG_BAR_OFF;

		iowrite32(val, adev->bar_reg + bar_off);
	} else if (phys_off >= ARIES_INTERNAL_START && phys_off < ARIES_INTERNAL_END) {
		u64 bar_off = (phys_off - ARIES_INTERNAL_START) + ARIES_INTERNAL_BAR_OFF;

		iowrite32(val, adev->bar_internal + bar_off);
	}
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

void aries_cluster_write_irq(struct aries_open_dev *adev, int cluster, u32 val)
{
	u64 addr = ARIES_CLUSTER_REG_IRQ_BASE + (u64)cluster * 0x1000ULL;

	aries_npu_write32(adev, val, addr);
}

static void aries_set_zero_fan(struct aries_open_dev *adev, bool enable)
{
	union aries_reg_mon_ctrl reg;
	int i;

	if (!aries_open_pci_online(adev->pdev))
		return;

	reg.raw = aries_npu_read32(adev, ARIES_REG_MON_CONTROL);
	if (reg.raw == ARIES_INVALID_MMIO_VAL)
		return;

	if (reg.zero_fan_support && reg.zero_fan_mode != (u32)enable) {
		reg.zero_fan_support = 0;
		reg.zero_fan_mode = enable ? 1U : 0U;
		aries_npu_write32(adev, reg.raw, ARIES_REG_MON_CONTROL);
		for (i = 0; i < 3000; i++) {
			if (!aries_open_pci_online(adev->pdev))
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
	if (!adev || !aries_open_pci_online(adev->pdev))
		return;

	if (enable) {
		aries_npu_write32(adev, 0x0, ARIES_REG_CLK_GATE_TOP);
		aries_set_zero_fan(adev, false);
	} else {
		aries_set_zero_fan(adev, true);
		aries_npu_write32(adev, 0x1, ARIES_REG_CLK_GATE_TOP);
		aries_npu_write32(adev, 0xC, ARIES_REG_CLK_GATE_SUB);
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
	if (!aries_open_pci_online(adev->pdev))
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
	if (!aries_open_pci_online(adev->pdev))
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

	if (!aries_open_pci_online(adev->pdev) || adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS);
	return (s8)r.temp_mem;
}

int aries_tel_temp_pcie(struct aries_open_dev *adev)
{
	union aries_reg_mon_status r;

	if (!aries_open_pci_online(adev->pdev) || adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS);
	return (s8)r.temp_pcie;
}

int aries_tel_temp_misc(struct aries_open_dev *adev)
{
	union aries_reg_mon_status2 r;

	if (!aries_open_pci_online(adev->pdev) || adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS2);
	return (int)r.temp_misc;
}

int aries_tel_fan_duty(struct aries_open_dev *adev)
{
	if (!aries_open_pci_online(adev->pdev))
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

	if (!aries_open_pci_online(adev->pdev) || adev->fw_pre_1_2_4)
		return 0;
	r.raw = aries_npu_read32(adev, ARIES_REG_MON_STATUS2);
	return (int)r.chip_id;
}

int aries_tel_set_extra_pmic(struct aries_open_dev *adev, int pmic_id)
{
	if (!aries_open_pci_online(adev->pdev))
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
	if (!aries_open_pci_online(adev->pdev))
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

	if (!aries_open_pci_online(adev->pdev))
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
	case 0x546E: { /* TPS546E25 Linear11 current */
		s32 mant = (s32)(reg.current_raw & 0x07FFU);
		s32 exp = (s32)((reg.current_raw >> 11) & 0x1FU);
		s32 ma;

		if (mant & 0x0400)
			mant |= ~0x07FF;
		if (exp & 0x0010)
			exp |= ~0x001F;

		ma = mant * 1000;
		if (exp < 0)
			ma >>= (-exp);
		else if (exp < 16)
			ma <<= exp;

		switch (metric) {
		case ARIES_PWR_MW: return (int)(((s64)reg.voltage_raw * (s64)ma) / 1000LL);
		case ARIES_PWR_MV: return (int)reg.voltage_raw;
		case ARIES_PWR_MA: return ma;
		}
		break;
	}
	default:
		break;
	}

	return 0;
}

/* Interrupt handling (supports both 1-vector and 32-vector MSI/MSI-X) */
static irqreturn_t aries_irq_hard_single(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	u32 status;

	(void)irq;
	if (!aries_open_pci_online(adev->pdev))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status == 0 || status == ARIES_INVALID_MMIO_VAL)
		return IRQ_NONE;

	aries_breg_write(adev, 0, ARIES_BREG_IMASK_HOST);
	return IRQ_WAKE_THREAD;
}

static irqreturn_t aries_irq_thread_single(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	u32 status;
	irqreturn_t ret = IRQ_NONE;

	(void)irq;
	if (!aries_open_pci_online(adev->pdev))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status == ARIES_INVALID_MMIO_VAL)
		return IRQ_NONE;

	aries_breg_write(adev, status, ARIES_BREG_ISTATUS_HOST);
	aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_IMASK_HOST);

	if (status & 0xFFFFU) {
		aries_dma_irq_notify(adev, status);
		ret = IRQ_HANDLED;
	}
	if (status & BIT(24)) {
		aries_core_irq_notify(adev);
		ret = IRQ_HANDLED;
	}
	return ret;
}

static irqreturn_t aries_irq_dma_vec(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	u32 status;

	(void)irq;
	if (!aries_open_pci_online(adev->pdev))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST) & 0xFFFFU;
	if (!status || status == 0xFFFFU)
		return IRQ_NONE;

	aries_breg_write(adev, status, ARIES_BREG_ISTATUS_HOST);
	aries_dma_irq_notify(adev, status);
	return IRQ_HANDLED;
}

static irqreturn_t aries_irq_npu_hard(int irq, void *data)
{
	struct aries_open_dev *adev = data;
	u32 status;

	(void)irq;
	if (!aries_open_pci_online(adev->pdev))
		return IRQ_NONE;

	status = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	if (status == ARIES_INVALID_MMIO_VAL || !(status & BIT(24)))
		return IRQ_NONE;

	aries_breg_write(adev, BIT(24), ARIES_BREG_ISTATUS_HOST);
	return IRQ_WAKE_THREAD;
}

static irqreturn_t aries_irq_npu_thread(int irq, void *data)
{
	struct aries_open_dev *adev = data;

	(void)irq;
	if (!aries_open_pci_online(adev->pdev))
		return IRQ_NONE;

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
			pci_free_irq(adev->pdev, (unsigned int)v, adev);
			adev->irq_requested[v] = false;
		}
	}
}

int aries_pci_hw_init(struct aries_open_dev *adev)
{
	struct pci_dev *pdev = adev->pdev;
	unsigned int max_vecs;
	int ret, v;

	ret = pcim_enable_device(pdev);
	if (ret < 0) {
		dev_err(&pdev->dev, "pcim_enable_device failed: %d\n", ret);
		return ret;
	}
	pci_set_master(pdev);

	adev->bar_dma = aries_open_iomap_bar(pdev, ARIES_BAR_DMA, ARIES_OPEN_DRIVER_NAME);
	if (IS_ERR(adev->bar_dma)) {
		ret = PTR_ERR(adev->bar_dma);
		adev->bar_dma = NULL;
		dev_err(&pdev->dev, "failed to map BAR0: %d\n", ret);
		return ret;
	}

	adev->bar_reg = aries_open_iomap_bar(pdev, ARIES_BAR_REG, ARIES_OPEN_DRIVER_NAME);
	if (IS_ERR(adev->bar_reg)) {
		ret = PTR_ERR(adev->bar_reg);
		adev->bar_reg = NULL;
		dev_err(&pdev->dev, "failed to map BAR2: %d\n", ret);
		return ret;
	}

	adev->bar_internal = aries_open_iomap_bar(pdev, ARIES_BAR_INTERNAL, ARIES_OPEN_DRIVER_NAME);
	if (IS_ERR(adev->bar_internal)) {
		ret = PTR_ERR(adev->bar_internal);
		adev->bar_internal = NULL;
		dev_err(&pdev->dev, "failed to map BAR4: %d\n", ret);
		return ret;
	}

	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(64));
	if (ret < 0) {
		ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
		if (ret < 0) {
			dev_err(&pdev->dev, "failed to set 64/32-bit DMA mask: %d\n", ret);
			return ret;
		}
	}
	adev->dma_max_seg = aries_open_max_dma_segment(pdev);

	/* Try 32-vector MSI/MSI-X first (if configured), gracefully falling back to 1 vector */
	max_vecs = clamp_t(unsigned int, aries_msi_vectors_req, 1U, 32U);
	ret = pci_alloc_irq_vectors(pdev, 1, max_vecs, PCI_IRQ_ALL_TYPES);
	if (ret < 1) {
		dev_err(&pdev->dev, "pci_alloc_irq_vectors failed: %d\n", ret);
		return ret;
	}
	adev->irq_vectors = ret;

	aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
	aries_breg_write(adev, 0xFFFFFFFFU, ARIES_BREG_ISTATUS_HOST);

	if (adev->irq_vectors >= 32) {
		static const int dma_vecs[] = { 0, 1, 2, 3, 8, 9, 10, 11 };

		for (v = 0; v < (int)ARRAY_SIZE(dma_vecs); v++) {
			int vec = dma_vecs[v];

			ret = pci_request_irq(pdev, (unsigned int)vec, aries_irq_dma_vec, NULL,
					      adev, "aries%d-dma%d", adev->index, vec);
			if (ret < 0) {
				release_requested_irqs(adev);
				pci_free_irq_vectors(pdev);
				return ret;
			}
			adev->irq_requested[vec] = true;
		}

		ret = pci_request_irq(pdev, 24, aries_irq_npu_hard, aries_irq_npu_thread, adev,
				      "aries%d-npu", adev->index);
		if (ret < 0) {
			release_requested_irqs(adev);
			pci_free_irq_vectors(pdev);
			return ret;
		}
		adev->irq_requested[24] = true;
	} else {
		ret = pci_request_irq(pdev, 0, aries_irq_hard_single, aries_irq_thread_single,
				      adev, "aries%d", adev->index);
		if (ret < 0) {
			pci_free_irq_vectors(pdev);
			return ret;
		}
		adev->irq_requested[0] = true;
	}

	aries_breg_write(adev, ARIES_IMASK_HOST_ACTIVE, ARIES_BREG_IMASK_HOST);
	adev->npu_done_prev = aries_npu_read32(adev, ARIES_REG_NPU_DONE_TOGGLE);
	adev->fw_pre_1_2_4 = fw_is_pre_1_2_4(adev);
	adev->signal_mode = fw_at_least(adev, 0, 12) ? ARIES_SIG_INTERRUPT : ARIES_SIG_POLL;

	populate_driver_info(adev);

	dev_info(&pdev->dev,
		 "aries%d ready (MSI vectors=%d, poll_dma<=%uB, fw_pre_1.2.4=%d)\n",
		 adev->index, adev->irq_vectors, aries_poll_dma_threshold, adev->fw_pre_1_2_4);
	return 0;
}

void aries_pci_hw_cleanup(struct aries_open_dev *adev)
{
	struct pci_dev *pdev = adev->pdev;

	if (aries_open_pci_online(pdev)) {
		aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
		aries_breg_write(adev, 0xFFFFFFFFU, ARIES_BREG_ISTATUS_HOST);
	}

	release_requested_irqs(adev);

	if (aries_open_pci_online(pdev))
		aries_dma_abort_all(adev);

	if (adev->irq_vectors > 0) {
		pci_free_irq_vectors(pdev);
		adev->irq_vectors = 0;
	}
}

void aries_pci_hw_suspend(struct aries_open_dev *adev)
{
	if (!aries_open_pci_online(adev->pdev))
		return;
	adev->imask_saved = aries_breg_read(adev, ARIES_BREG_IMASK_HOST);
	aries_breg_write(adev, 0x0, ARIES_BREG_IMASK_HOST);
	aries_breg_write(adev, 0xFFFFFFFFU, ARIES_BREG_ISTATUS_HOST);
}

void aries_pci_hw_resume(struct aries_open_dev *adev)
{
	if (!aries_open_pci_online(adev->pdev))
		return;
	aries_breg_write(adev, adev->imask_saved, ARIES_BREG_IMASK_HOST);
	adev->npu_done_prev = aries_npu_read32(adev, ARIES_REG_NPU_DONE_TOGGLE);
}

int aries_pci_mmap_bar(struct aries_open_dev *adev, struct vm_area_struct *vma)
{
	unsigned long addr = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long bar_off;
	int bar_idx = ARIES_BAR_REG;
	unsigned long pfn;

	if (!aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (size == 0 || addr + size < addr)
		return -EINVAL;

	if (addr >= ARIES_NPU_REG_START && addr + size <= ARIES_NPU_REG_END) {
		bar_off = ARIES_NPU_REG_BAR_OFF + (addr - ARIES_NPU_REG_START);
	} else if (addr >= ARIES_SYS_REG_START && addr + size <= ARIES_SYS_REG_END) {
		bar_off = ARIES_SYS_REG_BAR_OFF + (addr - ARIES_SYS_REG_START);
	} else if (addr >= ARIES_INTERNAL_START && addr + size <= ARIES_INTERNAL_END) {
		bar_off = ARIES_INTERNAL_BAR_OFF + (addr - ARIES_INTERNAL_START);
		bar_idx = ARIES_BAR_INTERNAL;
	} else {
		return -EINVAL;
	}

	pfn = (pci_resource_start(adev->pdev, bar_idx) + bar_off) >> PAGE_SHIFT;
	if (bar_idx == ARIES_BAR_INTERNAL)
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	else
		vma->vm_page_prot = pgprot_device(vma->vm_page_prot);

	return io_remap_pfn_range(vma, vma->vm_start, pfn, size, vma->vm_page_prot);
}

ssize_t aries_pci_bar_rw(struct aries_open_dev *adev, char __user *buf, size_t count,
			 loff_t off, bool write)
{
	u32 val;

	if (!aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (count != sizeof(u32))
		return -EINVAL;

	if (write) {
		if (copy_from_user(&val, buf, sizeof(val)))
			return -EFAULT;
		aries_npu_write32(adev, val, (u64)off);
	} else {
		val = aries_npu_read32(adev, (u64)off);
		if (copy_to_user(buf, &val, sizeof(val)))
			return -EFAULT;
	}
	return (ssize_t)count;
}
