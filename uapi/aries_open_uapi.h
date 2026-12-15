/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Userspace ABI
 *
 * Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-16.
 */

#ifndef _UAPI_ARIES_OPEN_H_
#define _UAPI_ARIES_OPEN_H_

#include <linux/ioctl.h>
#include <linux/types.h>

#ifndef __KERNEL__
#include <stdbool.h>
#include <stdint.h>
#endif

#define ARIES_IOC_MAGIC          'A'
#define ARIES_NUM_CLUSTERS       2
#define ARIES_NUM_CORES          5
#define ARIES_NUM_ALL_CORES      (ARIES_NUM_CLUSTERS * ARIES_NUM_CORES)
#define TOTAL_TIME_QUEUE_ENTRIES 128

/* Compatible standard ABI version reported in struct aries_driver_info */
#define ARIES_DRIVER_VERSION_MAJOR 1
#define ARIES_DRIVER_VERSION_MINOR 15
#define ARIES_DRIVER_VERSION_PATCH 0
#define ARIES_DRIVER_VERSION_REV   1

/* FAST_ABI extension version */
#define ARIES_OPEN_FAST_ABI_VERSION 1
#define ARIES_OPEN_MAX_BATCH_OPS    32

/* Feature flags reported by ARIES_OPEN_IOC_FAST_INFO */
#define ARIES_OPEN_FEAT_POLLED_DMA   (1ULL << 0)
#define ARIES_OPEN_FEAT_BATCH_CQ     (1ULL << 1)
#define ARIES_OPEN_FEAT_HWMON        (1ULL << 2)
#define ARIES_OPEN_FEAT_MSIX_MULTI   (1ULL << 3)
#define ARIES_OPEN_FEAT_HOTPLUG_SAFE (1ULL << 4)

/* Flags for struct aries_open_cq_op */
#define ARIES_OPEN_OP_USE_CQ    (1U << 0)
#define ARIES_OPEN_OP_WAIT_DONE (1U << 1)

/* Flags for struct aries_open_dma_poll_job */
#define ARIES_OPEN_DMA_FORCE_IRQ  (1U << 0)
#define ARIES_OPEN_DMA_FORCE_POLL (1U << 1)

/* Standard ARIES ioctls */
#define ARIES_IOC_RESET                _IO  (ARIES_IOC_MAGIC, 0)
#define ARIES_IOC_DRIVER_INFO          _IOR (ARIES_IOC_MAGIC, 1, struct aries_driver_info)
#define ARIES_IOC_POST_INFER           _IOW (ARIES_IOC_MAGIC, 4, struct aries_core_selection)
#define ARIES_IOC_WAIT_DONE            _IOW (ARIES_IOC_MAGIC, 5, struct aries_core_selection_with_timeout)
#define ARIES_IOC_GET_SIGNAL_TYPE      _IO  (ARIES_IOC_MAGIC, 6)
#define ARIES_IOC_GET_TEMPERATURE      _IO  (ARIES_IOC_MAGIC, 7)
#define ARIES_IOC_GET_CLOCK_NPU        _IO  (ARIES_IOC_MAGIC, 8)
#define ARIES_IOC_GET_CLOCK_NOC        _IO  (ARIES_IOC_MAGIC, 9)
#define ARIES_IOC_GET_CRC              _IO  (ARIES_IOC_MAGIC, 11)
#define ARIES_IOC_GET_TOTAL_POWER      _IO  (ARIES_IOC_MAGIC, 14)
#define ARIES_IOC_GET_TOTAL_CURRENT    _IO  (ARIES_IOC_MAGIC, 15)
#define ARIES_IOC_GET_EXTRA_POWER      _IO  (ARIES_IOC_MAGIC, 16)
#define ARIES_IOC_GET_EXTRA_CURRENT    _IO  (ARIES_IOC_MAGIC, 17)
#define ARIES_IOC_GET_MONITOR_INFO     _IOWR(ARIES_IOC_MAGIC, 23, struct aries_core_monitor_req)
#define ARIES_IOC_POST_INFER_CQ        _IOW (ARIES_IOC_MAGIC, 24, struct aries_core_selection_with_value)
#define ARIES_IOC_GET_FD_COUNT         _IO  (ARIES_IOC_MAGIC, 25)
#define ARIES_IOC_SET_PMIC_ID          _IO  (ARIES_IOC_MAGIC, 28)
#define ARIES_IOC_GET_PMIC_ID          _IO  (ARIES_IOC_MAGIC, 29)
#define ARIES_IOC_GET_EXTRA_VOLTAGE    _IO  (ARIES_IOC_MAGIC, 30)
#define ARIES_IOC_GET_TOTAL_VOLTAGE    _IO  (ARIES_IOC_MAGIC, 31)
#define ARIES_IOC_GET_FAN_DUTY         _IO  (ARIES_IOC_MAGIC, 32)
#define ARIES_IOC_LOCK_CORES           _IOWR(ARIES_IOC_MAGIC, 33, struct aries_core_selection_with_mode)
#define ARIES_IOC_UNLOCK_CORES         _IOW (ARIES_IOC_MAGIC, 34, struct aries_core_selection)
#define ARIES_IOC_ALLOC_NPU_DDR        _IOWR(ARIES_IOC_MAGIC, 35, aries_memory)
#define ARIES_IOC_FREE_NPU_DDR         _IOW (ARIES_IOC_MAGIC, 36, aries_memory)
#define ARIES_IOC_CAPTURE_SNAPSHOT     _IO  (ARIES_IOC_MAGIC, 37)
#define ARIES_IOC_RELEASE_SNAPSHOT     _IO  (ARIES_IOC_MAGIC, 38)
#define ARIES_IOC_READ_SNAPSHOT        _IOR (ARIES_IOC_MAGIC, 39, struct aries_snapshot_result)
#define ARIES_IOC_GET_TEMPERATURE_MISC _IO  (ARIES_IOC_MAGIC, 40)
#define ARIES_IOC_GET_CHIP_ID          _IO  (ARIES_IOC_MAGIC, 41)
#define ARIES_IOC_DMA_ALLOC            _IOW (ARIES_IOC_MAGIC, 42, aries_dma_memory)
#define ARIES_IOC_DMA_FREE             _IOW (ARIES_IOC_MAGIC, 43, aries_dma_memory)
#define ARIES_IOC_DMA_TRANSACTION      _IOW (ARIES_IOC_MAGIC, 44, aries_dma_job)

/* FAST_ABI v1 ioctls */
#define ARIES_OPEN_IOC_FAST_INFO       _IOR (ARIES_IOC_MAGIC, 0x80, struct aries_open_fast_info)
#define ARIES_OPEN_IOC_DMA_POLL        _IOW (ARIES_IOC_MAGIC, 0x81, struct aries_open_dma_poll_job)
#define ARIES_OPEN_IOC_SUBMIT_BATCH    _IOWR(ARIES_IOC_MAGIC, 0x82, struct aries_open_cq_batch)

struct aries_driver_info {
	union {
		__u32 m[4];
		struct {
			union {
				__u32 m;
				struct {
					__u16 vid;
					__u16 did;
				};
			} main, sub;
		};
		struct {
			__u32 reserved0 : 32;
			__u32 version_minor : 10;
			__u32 version_major : 6;
			__u32 dram_type : 3;
			__u32 board_type : 3;
			__u32 product_type : 2;
			__u32 revision_number : 4;
			__u32 device_type : 4;
			__u32 device_id : 8;
			__u32 reserved1 : 8;
			__u32 version_patch : 15;
			__u32 version_patch_en : 1;
		};
	} card;
	union {
		__u32 m[4];
		struct {
			__u32 gen : 8;
			__u32 lanes : 8;
			__u32 rev : 8;
			__u32 en : 1;
			__u32 : 0;
			union {
				__u32 m;
				struct {
					__u8 rev_id;
					__u8 prog_if;
					__u8 sub_class;
					__u8 base_class;
				};
			} class_code;
		};
	} pcie;
	union {
		__u32 m[8];
		struct {
			struct {
				__u16 major;
				__u16 minor;
				__u16 patch;
				__u16 revision;
			} version;
			__u32 matched_firmware_revision : 4;
			__u32 : 0;
			__u32 git_commit_id;
			struct {
				__u16 active;
				__u16 monitor;
			} ref_count;
		};
	} driver;
	union {
		__u32 m[4];
		struct {
			__u16 size : 3;
			__u16 reserved2 : 11;
			__u16 type : 2;
			__u16 id[7];
		};
	} slot;
	__u32 reserved[12];
};

struct aries_core_selection {
	bool cores[ARIES_NUM_ALL_CORES];
};

enum aries_lock_core_mode {
	ARIES_LOCK_CORE_SINGLE = 0,
	ARIES_LOCK_CORE_CLUSTER = 1,
	ARIES_LOCK_CORE_ALL = 2,
};

struct aries_core_selection_with_mode {
	struct aries_core_selection selection;
	__u32 mode;
	__u64 last_lock_count;
	__u64 current_lock_count;
};

struct aries_core_selection_with_timeout {
	struct aries_core_selection selection;
	long timeout_ms;
};

struct aries_core_selection_with_value {
	struct aries_core_selection selection;
	__u32 value;
};

struct time_est {
	__s64 begin_time_us;
	__s64 end_time_us;
	int pid;
};

struct aries_core_monitor_req {
	struct time_est *npu_ts_us;
	int idx_head[ARIES_NUM_ALL_CORES];
};

struct process_info {
	int pid;
	int count;
	__u64 mem_used;
};

struct aries_snapshot_result {
	bool eos;
	struct process_info info;
};

typedef struct {
	void *handle;
	__u64 phy_addr;
	__u64 byte_size;
	__u32 byte_alignment : 5;
	__u32 : 0;
	__u32 hash_code;
} aries_memory;

typedef struct {
	void *handle;
	__u64 user_ptr;
	__u64 byte_size;
	__u32 direction;
} aries_dma_memory;

typedef struct {
	void *handle;
	__u64 phy_addr;
	__u64 user_ptr;
	__u64 byte_size;
	__u32 byte_offset;
	__u32 direction;
} aries_dma_job;

/* FAST_ABI v1 structures */
struct aries_open_fast_info {
	__u32 abi_version;
	__u32 poll_dma_threshold;
	__u64 feature_flags;
	__u32 msi_vectors;
	__u32 ddr_banks;
	__u64 ddr_total_bytes;
	__u64 ddr_free_bytes;
	__u32 active_fds;
	__u32 monitor_fds;
	__u32 hwmon_registered;
	__u32 max_dma_bytes;
	__u32 reserved[4];
};

struct aries_open_dma_poll_job {
	__u64 phy_addr;
	__u64 user_ptr;
	__u64 byte_size;
	__u32 byte_offset;
	__u32 direction;
	__u32 poll_timeout_us;
	__u32 flags;
};

struct aries_open_cq_op {
	__u32 core_mask;
	__u32 cq_value;
	__u32 flags;
	__u32 timeout_ms;
};

struct aries_open_cq_batch {
	__u32 count;
	__u32 submitted;
	__u32 flags;
	__u32 reserved;
	struct aries_open_cq_op ops[ARIES_OPEN_MAX_BATCH_OPS];
};

#endif /* _UAPI_ARIES_OPEN_H_ */
