/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Linux hwmon & sysfs Telemetry
 *
 * Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-16.
 */

#include <linux/device.h>
#include <linux/hwmon.h>
#include <linux/kobject.h>
#include <linux/slab.h>
#include <linux/sysfs.h>

#include "aries_compat.h"
#include "aries_open.h"

/* ---------------- Linux hwmon interface ---------------- */

static const char *const aries_temp_labels[] = {
	"bus",
	"npu_ne",
	"memory",
	"pcie",
};

static const char *const aries_in_labels[] = {
	"total",
	"extra",
};

static const char *const aries_curr_labels[] = {
	"total",
	"extra",
};

static const char *const aries_power_labels[] = {
	"total",
	"extra",
};

static umode_t aries_hwmon_is_visible(const void *drvdata, enum hwmon_sensor_types type,
				      u32 attr, int channel)
{
	(void)drvdata;
	switch (type) {
	case hwmon_temp:
		if ((attr == hwmon_temp_input || attr == hwmon_temp_label) && channel < 4)
			return 0444;
		break;
	case hwmon_in:
		if ((attr == hwmon_in_input || attr == hwmon_in_label) && channel < 2)
			return 0444;
		break;
	case hwmon_curr:
		if ((attr == hwmon_curr_input || attr == hwmon_curr_label) && channel < 2)
			return 0444;
		break;
	case hwmon_power:
		if ((attr == hwmon_power_input || attr == hwmon_power_label) && channel < 2)
			return 0444;
		break;
	case hwmon_pwm:
		if (attr == hwmon_pwm_input && channel == 0)
			return 0444;
		break;
	default:
		break;
	}
	return 0;
}

static int aries_hwmon_read(struct device *dev, enum hwmon_sensor_types type,
			    u32 attr, int channel, long *val)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);
	int raw;

	if (!adev || atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	switch (type) {
	case hwmon_temp:
		if (attr != hwmon_temp_input)
			return -EOPNOTSUPP;
		switch (channel) {
		case 0: raw = aries_tel_temp_bus(adev); break;
		case 1: raw = aries_tel_temp_ne(adev); break;
		case 2: raw = aries_tel_temp_mem(adev); break;
		case 3: raw = aries_tel_temp_pcie(adev); break;
		default: return -EOPNOTSUPP;
		}
		if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
			return -ENODEV;
		*val = (long)raw * 1000L; /* millidegrees Celsius */
		return 0;
	case hwmon_in:
		if (attr != hwmon_in_input || channel > 1)
			return -EOPNOTSUPP;
		raw = aries_tel_power(adev, ARIES_PWR_MV, channel == 1);
		if (raw < 0)
			return raw;
		*val = (long)raw; /* millivolts */
		return 0;
	case hwmon_curr:
		if (attr != hwmon_curr_input || channel > 1)
			return -EOPNOTSUPP;
		raw = aries_tel_power(adev, ARIES_PWR_MA, channel == 1);
		if (raw < 0)
			return raw;
		*val = (long)raw; /* milliamperes */
		return 0;
	case hwmon_power:
		if (attr != hwmon_power_input || channel > 1)
			return -EOPNOTSUPP;
		raw = aries_tel_power(adev, ARIES_PWR_MW, channel == 1);
		if (raw < 0)
			return raw;
		*val = (long)raw * 1000L; /* microwatts */
		return 0;
	case hwmon_pwm:
		if (attr != hwmon_pwm_input || channel != 0)
			return -EOPNOTSUPP;
		raw = aries_tel_fan_duty(adev);
		if (raw < 0)
			return raw;
		*val = clamp_val((long)raw * 255L / 100L, 0L, 255L);
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static int aries_hwmon_read_string(struct device *dev, enum hwmon_sensor_types type,
				   u32 attr, int channel, const char **str)
{
	(void)dev;
	switch (type) {
	case hwmon_temp:
		if (attr == hwmon_temp_label && channel >= 0 && channel < 4) {
			*str = aries_temp_labels[channel];
			return 0;
		}
		break;
	case hwmon_in:
		if (attr == hwmon_in_label && channel >= 0 && channel < 2) {
			*str = aries_in_labels[channel];
			return 0;
		}
		break;
	case hwmon_curr:
		if (attr == hwmon_curr_label && channel >= 0 && channel < 2) {
			*str = aries_curr_labels[channel];
			return 0;
		}
		break;
	case hwmon_power:
		if (attr == hwmon_power_label && channel >= 0 && channel < 2) {
			*str = aries_power_labels[channel];
			return 0;
		}
		break;
	default:
		break;
	}
	return -EOPNOTSUPP;
}

static const struct hwmon_channel_info *const aries_hwmon_info[] = {
	HWMON_CHANNEL_INFO(temp,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL,
			   HWMON_T_INPUT | HWMON_T_LABEL),
	HWMON_CHANNEL_INFO(in,
			   HWMON_I_INPUT | HWMON_I_LABEL,
			   HWMON_I_INPUT | HWMON_I_LABEL),
	HWMON_CHANNEL_INFO(curr,
			   HWMON_C_INPUT | HWMON_C_LABEL,
			   HWMON_C_INPUT | HWMON_C_LABEL),
	HWMON_CHANNEL_INFO(power,
			   HWMON_P_INPUT | HWMON_P_LABEL,
			   HWMON_P_INPUT | HWMON_P_LABEL),
	HWMON_CHANNEL_INFO(pwm, HWMON_PWM_INPUT),
	NULL
};

static const struct hwmon_ops aries_hwmon_ops = {
	.is_visible = aries_hwmon_is_visible,
	.read = aries_hwmon_read,
	.read_string = aries_hwmon_read_string,
};

static const struct hwmon_chip_info aries_hwmon_chip = {
	.ops = &aries_hwmon_ops,
	.info = ARIES_HWMON_INFO_PTR(aries_hwmon_info),
};

/* ---------------- Device sysfs attributes ---------------- */

static ssize_t device_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	return sysfs_emit(buf, "%u\n", adev->info.card.device_type);
}
static DEVICE_ATTR_RO(device_type);

static ssize_t product_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	return sysfs_emit(buf, "%u\n", adev->info.card.product_type);
}
static DEVICE_ATTR_RO(product_type);

static ssize_t board_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	return sysfs_emit(buf, "%u\n", adev->info.card.board_type);
}
static DEVICE_ATTR_RO(board_type);

static ssize_t dram_capacity_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	return sysfs_emit(buf, "%u\n", 1U << (adev->info.card.dram_type + 1));
}
static DEVICE_ATTR_RO(dram_capacity);

static ssize_t power_total_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);
	int val = aries_tel_power(adev, ARIES_PWR_MW, false);

	(void)attr;
	if (val < 0)
		return val;
	return sysfs_emit(buf, "%d\n", val);
}
static DEVICE_ATTR_RO(power_total);

static ssize_t power_npu_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);
	int val = aries_tel_power(adev, ARIES_PWR_MW, true);

	(void)attr;
	if (val < 0)
		return val;
	return sysfs_emit(buf, "%d\n", val);
}
static DEVICE_ATTR_RO(power_npu);

static ssize_t clock_npu_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);
	int val = aries_tel_clock_npu(adev);

	(void)attr;
	if (val < 0)
		return val;
	return sysfs_emit(buf, "%d\n", val);
}
static DEVICE_ATTR_RO(clock_npu);

static ssize_t clock_bus_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);
	int val = aries_tel_clock_noc(adev);

	(void)attr;
	if (val < 0)
		return val;
	return sysfs_emit(buf, "%d\n", val);
}
static DEVICE_ATTR_RO(clock_bus);

static ssize_t temperature_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	return sysfs_emit(buf, "%d\n", aries_tel_temp_bus(adev));
}
static DEVICE_ATTR_RO(temperature);

static ssize_t version_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	return sysfs_emit(buf, "%u\n", aries_tel_fw_version(adev));
}
static DEVICE_ATTR_RO(version);

static ssize_t crc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct aries_open_dev *adev = dev_get_drvdata(dev);

	(void)attr;
	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	return sysfs_emit(buf, "%u\n", aries_tel_fw_crc(adev));
}
static DEVICE_ATTR_RO(crc);

static ssize_t fast_abi_version_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	(void)dev;
	(void)attr;
	return sysfs_emit(buf, "%u\n", ARIES_OPEN_FAST_ABI_VERSION);
}
static DEVICE_ATTR_RO(fast_abi_version);

static struct attribute *aries_chip_attrs[] = {
	&dev_attr_device_type.attr,
	&dev_attr_product_type.attr,
	&dev_attr_board_type.attr,
	&dev_attr_dram_capacity.attr,
	&dev_attr_power_total.attr,
	&dev_attr_power_npu.attr,
	&dev_attr_clock_npu.attr,
	&dev_attr_clock_bus.attr,
	&dev_attr_temperature.attr,
	&dev_attr_version.attr,
	&dev_attr_crc.attr,
	&dev_attr_fast_abi_version.attr,
	NULL
};

static const struct attribute_group aries_chip_attr_group = {
	.attrs = aries_chip_attrs,
};

const struct attribute_group *aries_chip_attr_groups[] = {
	&aries_chip_attr_group,
	NULL
};

/* ---------------- Cluster / Core kobject hierarchy ---------------- */

static ssize_t core_state_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct aries_core_sysfs *cs = container_of(kobj, struct aries_core_sysfs, kobj);

	(void)attr;
	return sysfs_emit(buf, "%d\n", (int)READ_ONCE(cs->slot->state));
}

static ssize_t core_infers_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct aries_core_sysfs *cs = container_of(kobj, struct aries_core_sysfs, kobj);

	(void)attr;
	return sysfs_emit(buf, "%llu\n", cs->slot->nr_infers);
}

static struct kobj_attribute core_state_attr = __ATTR(state, 0444, core_state_show, NULL);
static struct kobj_attribute core_infers_attr = __ATTR(nr_infers, 0444, core_infers_show, NULL);

static struct attribute *aries_core_attrs[] = {
	&core_state_attr.attr,
	&core_infers_attr.attr,
	NULL
};

static const struct attribute_group aries_core_attr_group = {
	.attrs = aries_core_attrs,
};

static void aries_noop_release(struct kobject *kobj)
{
	/* Lifetime is owned by parent struct aries_open_dev / arrays */
	(void)kobj;
}

static const struct kobj_type aries_ktype = {
	.release = aries_noop_release,
	.sysfs_ops = &kobj_sysfs_ops,
};

int aries_hwmon_and_sysfs_init(struct aries_open_dev *adev)
{
	int cl, idx, ret;

	adev->hwmon_dev = hwmon_device_register_with_info(&adev->pdev->dev,
							  ARIES_OPEN_DRIVER_NAME,
							  adev, &aries_hwmon_chip, NULL);
	if (IS_ERR(adev->hwmon_dev)) {
		dev_warn(&adev->pdev->dev, "hwmon registration failed: %ld\n",
			 PTR_ERR(adev->hwmon_dev));
		adev->hwmon_dev = NULL;
	}

	ret = kobject_init_and_add(&adev->npu_kobj, ARIES_KOBJ_TYPE_ARG(&aries_ktype),
				   &adev->dev.kobj, "npus");
	if (ret < 0)
		goto err_hwmon;

	adev->clusters = kcalloc(ARIES_NUM_CLUSTERS, sizeof(*adev->clusters), GFP_KERNEL);
	if (!adev->clusters) {
		ret = -ENOMEM;
		goto err_npu_kobj;
	}

	for (cl = 0; cl < ARIES_NUM_CLUSTERS; cl++) {
		static const int hw_ids[ARIES_NUM_CORES] = { 8, 0, 1, 2, 3 };

		ret = kobject_init_and_add(&adev->clusters[cl].kobj,
					   ARIES_KOBJ_TYPE_ARG(&aries_ktype),
					   &adev->npu_kobj, "cluster_%d", cl);
		if (ret < 0)
			goto err_clusters;

		adev->clusters[cl].cores = kcalloc(ARIES_NUM_CORES,
						   sizeof(*adev->clusters[cl].cores), GFP_KERNEL);
		if (!adev->clusters[cl].cores) {
			ret = -ENOMEM;
			goto err_clusters;
		}

		for (idx = 0; idx < ARIES_NUM_CORES; idx++) {
			struct aries_core_sysfs *cs = &adev->clusters[cl].cores[idx];

			cs->cluster_id = cl;
			cs->hw_core_id = hw_ids[idx];
			cs->slot = &adev->cores.slots[cl * ARIES_NUM_CORES + idx];

			ret = kobject_init_and_add(&cs->kobj,
						   ARIES_KOBJ_TYPE_ARG(&aries_ktype),
						   &adev->clusters[cl].kobj,
						   "core_%d", cs->hw_core_id);
			if (ret < 0)
				goto err_clusters;

			ret = sysfs_create_group(&cs->kobj, &aries_core_attr_group);
			if (ret < 0)
				goto err_clusters;
		}
	}

	return 0;

err_clusters:
	aries_hwmon_and_sysfs_cleanup(adev);
	return ret;
err_npu_kobj:
	kobject_put(&adev->npu_kobj);
err_hwmon:
	if (adev->hwmon_dev) {
		hwmon_device_unregister(adev->hwmon_dev);
		adev->hwmon_dev = NULL;
	}
	return ret;
}

void aries_hwmon_and_sysfs_cleanup(struct aries_open_dev *adev)
{
	int cl, idx;

	if (adev->hwmon_dev) {
		hwmon_device_unregister(adev->hwmon_dev);
		adev->hwmon_dev = NULL;
	}

	if (adev->clusters) {
		for (cl = 0; cl < ARIES_NUM_CLUSTERS; cl++) {
			if (adev->clusters[cl].cores) {
				for (idx = 0; idx < ARIES_NUM_CORES; idx++) {
					struct kobject *k = &adev->clusters[cl].cores[idx].kobj;

					if (k->state_initialized) {
						sysfs_remove_group(k, &aries_core_attr_group);
						kobject_put(k);
					}
				}
				kfree(adev->clusters[cl].cores);
				adev->clusters[cl].cores = NULL;
			}
			if (adev->clusters[cl].kobj.state_initialized)
				kobject_put(&adev->clusters[cl].kobj);
		}
		kfree(adev->clusters);
		adev->clusters = NULL;
	}

	if (adev->npu_kobj.state_initialized)
		kobject_put(&adev->npu_kobj);
}
