/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Internal Definitions
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-16.
 */

#ifndef _ARIES_OPEN_H_
#define _ARIES_OPEN_H_

#include <linux/atomic.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/dma-direction.h>
#include <linux/fs.h>
#include <linux/hwmon.h>
#include <linux/kobject.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/mm_types.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/rbtree.h>
#include <linux/rcupdate.h>
#include <linux/rhashtable.h>
#include <linux/rwsem.h>
#include <linux/scatterlist.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>

#include "uapi/aries_open_uapi.h"

#define ARIES_OPEN_DRIVER_NAME "aries_open"
#define ARIES_OPEN_DEVICE_NAME "aries"
#define ARIES_OPEN_MINOR_MAX   256
#define ARIES_OPEN_FW_REV      0

/* PCIe Vendor / Device IDs */
#define ARIES_PCI_VID_MOBILINT 0x209F
#define ARIES_PCI_DID_ARIES    0x0000

/* PCIe BAR indices */
#define ARIES_BAR_DMA          0
#define ARIES_BAR_REG          2
#define ARIES_BAR_INTERNAL     4

/* Minimum required BAR lengths */
#define ARIES_BAR0_MIN_LEN     0x500ULL
#define ARIES_BAR2_MIN_LEN     (ARIES_NPU_REG_BAR_OFF + (ARIES_NPU_REG_END - ARIES_NPU_REG_START))
#define ARIES_BAR4_MIN_LEN     (ARIES_INTERNAL_END - ARIES_INTERNAL_START)

/* Device physical address windows */
#define ARIES_SYS_REG_START        0x010000000ULL
#define ARIES_SYS_REG_END          0x010010000ULL
#define ARIES_SYS_REG_BAR_OFF      0x00F800000ULL

#define ARIES_NPU_REG_START        0x010300000ULL
#define ARIES_NPU_REG_END          0x010310000ULL
#define ARIES_NPU_REG_BAR_OFF      0x00FC10000ULL

#define ARIES_INTERNAL_START       0x100000000ULL
#define ARIES_INTERNAL_END         0x120000000ULL
#define ARIES_INTERNAL_BAR_OFF     0x0ULL

#define ARIES_L2SRAM0_START        0x109000000ULL
#define ARIES_L2SRAM0_END          0x10A000000ULL
#define ARIES_L2SRAM1_START        0x119000000ULL
#define ARIES_L2SRAM1_END          0x11A000000ULL

#define ARIES_DRAM_BASE_ADDR       0x800000000ULL
#define ARIES_DRAM_BANK_SIZE       0x100000000ULL /* 4 GiB per bank */
#define ARIES_MAX_DDR_BANKS        8

/* DMA pinning & polling safety limits */
#define ARIES_DMA_MAX_XFER_DEFAULT (256ULL * 1024ULL * 1024ULL)
#define ARIES_DMA_MAX_XFER_HARD    (1024ULL * 1024ULL * 1024ULL)
#define ARIES_DMA_MAX_FD_PINNED    (1024ULL * 1024ULL * 1024ULL)
#define ARIES_DMA_MAX_POLL_US       100000U
#define ARIES_CORE_POLL_WAIT_MAX_MS 60000LL
#define ARIES_CORE_WAIT_POLL_MAX_US 250U

/* System monitor / firmware register physical addresses */
#define ARIES_REG_CLK_GATE_TOP     0x010302014ULL
#define ARIES_REG_CLK_GATE_SUB     0x010302018ULL
#define ARIES_REG_POWER_EXTRA_0    0x010302040ULL
#define ARIES_REG_POWER_EXTRA_1    0x010302044ULL
#define ARIES_REG_POWER_TOTAL_0    0x010302048ULL
#define ARIES_REG_POWER_TOTAL_1    0x01030204CULL
#define ARIES_REG_MON_CONTROL2     0x010302050ULL
#define ARIES_REG_MON_STATUS       0x010302058ULL
#define ARIES_REG_MON_STATUS2      0x01030205CULL
#define ARIES_REG_CLOCK_NPU        0x010302060ULL
#define ARIES_REG_CLOCK_NOC        0x010302064ULL
#define ARIES_REG_MON_CONTROL      0x010302068ULL
#define ARIES_REG_FW_CRC           0x010302074ULL
#define ARIES_REG_FW_VERSION       0x010302078ULL
#define ARIES_REG_NPU_DONE_TOGGLE  0x01030207CULL

/* Per-core register base addresses */
#define ARIES_CORE_REG_CONTROL_BASE  0x010300008ULL
#define ARIES_CORE_REG_CMD_IN_BASE   0x01030000CULL
#define ARIES_CORE_REG_DBG_CFG_BASE  0x010300010ULL
#define ARIES_CORE_REG_DBG_DEP_BASE  0x010300028ULL
#define ARIES_CLUSTER_REG_IRQ_BASE   0x010300938ULL

#define ARIES_NUM_DBG_DEP_REGS     12
#define ARIES_LOCAL_CORES_PER_CL   4
#define ARIES_GLOBAL_CORE_HW_IDX   8

/* PLDA bridge register indices (4-byte stride in BAR0) */
enum aries_bridge_reg {
	ARIES_BREG_BRIDGE_VER    = 0,
	ARIES_BREG_IMASK_LOCAL   = 96,
	ARIES_BREG_ISTATUS_LOCAL = 97,
	ARIES_BREG_IMASK_HOST    = 98,
	ARIES_BREG_ISTATUS_HOST  = 99,
	ARIES_BREG_ISTATUS_DMA0  = 108,
	ARIES_BREG_DMA_BASE      = 256,
};

enum aries_dma_reg {
	ARIES_DREG_SRC_PARAM    = 0,
	ARIES_DREG_DST_PARAM    = 1,
	ARIES_DREG_SRC_ADDR_L   = 2,
	ARIES_DREG_SRC_ADDR_H   = 3,
	ARIES_DREG_DST_ADDR_L   = 4,
	ARIES_DREG_DST_ADDR_H   = 5,
	ARIES_DREG_LENGTH       = 6,
	ARIES_DREG_CONTROL      = 7,
	ARIES_DREG_STATUS       = 8,
	ARIES_DREG_PRC_LENGTH   = 9,
	ARIES_DREG_SHARE_ACCESS = 10,
	ARIES_DREG_PASID        = 11,
};

enum aries_dma_chan {
	ARIES_DMA_CHAN_0 = 0, /* Set 0: Host -> Card */
	ARIES_DMA_CHAN_1 = 1, /* Set 0: Card -> Host */
	ARIES_DMA_CHAN_2 = 2, /* Set 1: Host -> Card */
	ARIES_DMA_CHAN_3 = 3, /* Set 1: Card -> Host */
	ARIES_DMA_CHAN_MAX = 4,
};

enum aries_dma_state {
	ARIES_DMA_STATE_READY = 0,
	ARIES_DMA_STATE_OK = 1,
	ARIES_DMA_STATE_ERR = 2,
};

enum aries_signal_mode {
	ARIES_SIG_INTERRUPT = 0,
	ARIES_SIG_POLL = 1,
};

enum aries_core_state {
	ARIES_CORE_IDLE = 0,
	ARIES_CORE_RUNNING = 1,
	ARIES_CORE_DONE = 2,
};

enum aries_power_metric {
	ARIES_PWR_MW = 0,
	ARIES_PWR_MV = 1,
	ARIES_PWR_MA = 2,
};

/* PLDA 32-byte scatter-gather descriptor */
struct aries_dma_sg_desc {
	__le32 status;
	__le32 control;
	__le32 next_l;
	__le32 next_h;
	__le32 src_l;
	__le32 src_h;
	__le32 dst_l;
	__le32 dst_h;
};

struct aries_dma_desc_page {
	struct aries_dma_sg_desc *descs;
	dma_addr_t daddr;
};

struct aries_sg_mapping {
	struct sg_table sgt;
	struct page **pages;
	struct aries_dma_desc_page *desc_pages;
	unsigned int nr_desc_pages;
	unsigned int nr_descs;
	dma_addr_t first_desc_daddr;
	unsigned int nr_pages;
	u64 mapped_bytes;
	enum dma_data_direction dir;
	struct mm_struct *mm;
	struct pci_dev *pdev;
	struct list_head graveyard_node;
};

struct aries_open_dev;
struct aries_open_file;

struct aries_dma_ctx {
	u64 user_ptr;
	u64 byte_size;
	struct aries_sg_mapping map;
	struct rhash_head node;
	struct aries_open_dev *adev;
	struct aries_open_file *owner;
	struct kref refcount;
	enum dma_data_direction dir;
	atomic_t busy;
	bool quarantined;
	struct rcu_head rcu;
};

/* Red-black tree DDR allocator */
struct aries_mm_node {
	u64 key;
	struct rb_node rb;
	struct list_head dup_list;
};

struct aries_mm_tree {
	struct rb_root root;
	bool allow_dups;
};

struct aries_ddr_free_blk {
	struct aries_mm_node by_addr;
	struct aries_mm_node by_size;
};

struct aries_ddr_bank {
	u64 base;
	u64 total;
	u64 avail;
	struct aries_mm_tree addr_tree;
	struct aries_mm_tree size_tree;
};

struct aries_ddr_alloc_blk {
	u64 id;
	u64 addr;
	u64 size;
	struct rhash_head node;
	struct aries_ddr_bank *bank;
	struct aries_ddr_free_blk *spare_fblk;
};

struct aries_ddr_mgr {
	struct mutex lock;
	struct aries_ddr_bank banks[ARIES_MAX_DDR_BANKS];
	int num_banks;
	atomic64_t next_id;
};

struct aries_proc_ctx {
	pid_t pid;
	atomic_t refcount;
	atomic_t infer_count;
	atomic64_t mem_used;
	struct rhash_head node;
};

struct aries_snapshot_buf {
	bool captured;
	int count;
	int capacity;
	int cursor;
	struct process_info *entries;
};

struct aries_open_file {
	struct aries_open_dev *adev;
	bool monitor_mode;
	struct aries_proc_ctx *proc;
	struct aries_snapshot_buf snapshot;
	struct rhashtable ddr_allocs;
	struct rhashtable dma_ctxs;
	bool ddr_ht_init;
	bool dma_ht_init;
	atomic64_t pinned_bytes;
};

struct aries_core_slot {
	enum aries_core_state state;
	u64 nr_infers;
	s64 last_done_ts_us;
	wait_queue_head_t waitq;
	struct list_head waiters;
	struct aries_open_file *owner;
	u64 lock_count;
};

struct aries_core_mgr {
	struct mutex lock;
	struct aries_core_slot slots[ARIES_NUM_ALL_CORES];
	wait_queue_head_t waitq;
	atomic64_t avail_seq;
	u64 global_lock_count;
};

struct aries_dma_chan_state {
	struct mutex lock;
	wait_queue_head_t waitq;
	enum aries_dma_state state;
};

struct aries_core_sysfs {
	int cluster_id;
	int hw_core_id;
	struct aries_core_slot *slot;
	struct kobject kobj;
};

struct aries_cluster_sysfs {
	struct aries_core_sysfs *cores;
	struct kobject kobj;
};

struct aries_dma_irq_ctx {
	struct aries_open_dev *adev;
	u32 bit_mask;
};

struct aries_mmap_inode {
	struct inode *inode;
	struct list_head node;
};

struct aries_open_dev {
	struct pci_dev *pdev;
	struct cdev cdev;
	struct device dev;
	struct device *hwmon_dev;
	struct kobject npu_kobj;
	struct aries_cluster_sysfs *clusters;
	struct rw_semaphore io_sem;
	struct mutex mmap_list_lock;
	struct list_head mmap_inodes;
	atomic_t active_mmaps;

	void __iomem *bar_dma;
	void __iomem *bar_reg;
	void __iomem *bar_internal;
	bool bars_requested[6];
	bool pci_enabled;

	int index;
	int irq_vectors;
	bool irq_requested[32];
	bool irq_disabled[32];
	struct aries_dma_irq_ctx dma_irq_ctxs[32];
	enum aries_signal_mode signal_mode;
	bool fw_pre_1_2_4;
	u32 npu_done_prev;
	u32 imask_saved;
	atomic_t removing;
	atomic_t hw_gone;
	atomic_t suspended;
	atomic_t irq_storm_count;
	atomic_t irq_thread_active;
	spinlock_t imask_lock;
	atomic_t dma_dead;
	atomic_t dma_quarantined;
	bool dma_reset_verified;

	struct aries_driver_info info;
	struct mutex dev_lock;
	atomic_t active_fds;

	/* DMA channels & quarantine graveyard */
	atomic_t tx_rr;
	atomic_t rx_rr;
	struct aries_dma_chan_state dma_chans[ARIES_DMA_CHAN_MAX];
	unsigned int dma_max_seg;
	atomic64_t total_pinned_bytes;
	struct mutex graveyard_lock;
	struct list_head dma_graveyard;

	/* Compute cores and timing ring buffer */
	struct aries_core_mgr cores;
	spinlock_t done_lock;
	u32 end_ts_pending_mask;
	struct mutex ts_lock;
	struct time_est *ts_ring;
	int ts_head[ARIES_NUM_ALL_CORES];

	/* NPU DDR memory allocator and process registry */
	struct aries_ddr_mgr ddr;
	struct rhashtable proc_table;
	bool proc_ht_init;
	int proc_count;
};

/* Module parameters (aries_main.c) */
extern unsigned int aries_poll_dma_threshold;
extern unsigned int aries_msi_vectors_req;
extern unsigned long aries_max_dma_bytes;
extern unsigned int aries_core_wait_poll_us;

/* Shared rhashtable parameter descriptors */
extern const struct rhashtable_params aries_ddr_rht_params;
extern const struct rhashtable_params aries_dma_rht_params;
extern const struct rhashtable_params aries_proc_rht_params;

/* Device lifetime helpers (aries_main.c) */
void aries_dev_get(struct aries_open_dev *adev);
void aries_dev_put(struct aries_open_dev *adev);

/*
 * Lockless, hard-IRQ-safe online check for data/control hot paths.
 * Zero PCIe config reads; sticky hw_gone latches surprise removal once
 * confirmed by aries_open_confirm_online().
 */
static inline bool aries_open_dev_online_fast(struct aries_open_dev *adev)
{
	return adev && adev->pdev &&
	       !atomic_read(&adev->removing) &&
	       !atomic_read(&adev->hw_gone) &&
	       !pci_channel_offline(adev->pdev);
}

/* Inline sequence <-> (cluster, hw_core) helpers */
static inline int aries_seq_cluster(int seq)
{
	return seq / ARIES_NUM_CORES;
}

static inline int aries_seq_hw_core(int seq)
{
	int rem = seq % ARIES_NUM_CORES;

	return rem == 0 ? ARIES_GLOBAL_CORE_HW_IDX : (rem - 1);
}

static inline bool aries_core_is_done(struct aries_open_dev *adev, int seq)
{
	return smp_load_acquire(&adev->cores.slots[seq].state) != ARIES_CORE_RUNNING;
}

/* aries_pci.c */
u32 aries_breg_read(struct aries_open_dev *adev, enum aries_bridge_reg reg);
void aries_breg_write(struct aries_open_dev *adev, u32 val, enum aries_bridge_reg reg);
u32 aries_dreg_read(struct aries_open_dev *adev, enum aries_dma_chan chan, enum aries_dma_reg reg);
void aries_dreg_write(struct aries_open_dev *adev, u32 val, enum aries_dma_chan chan,
		      enum aries_dma_reg reg);
u32 aries_npu_read32(struct aries_open_dev *adev, u64 phys_off);
void aries_npu_write32(struct aries_open_dev *adev, u32 val, u64 phys_off);

u32 aries_core_read_status(struct aries_open_dev *adev, int cluster, int hw_core);
u32 aries_core_read_control(struct aries_open_dev *adev, int cluster, int hw_core);
void aries_core_write_control(struct aries_open_dev *adev, int cluster, int hw_core, u32 val);
void aries_core_write_cmd_in(struct aries_open_dev *adev, int cluster, int hw_core, u32 val);
u32 aries_core_read_control_launch(struct aries_open_dev *adev, int cluster, int hw_core);
void aries_core_write_control_launch(struct aries_open_dev *adev, int cluster, int hw_core, u32 val);
void aries_core_write_cmd_in_launch(struct aries_open_dev *adev, int cluster, int hw_core, u32 val);
void aries_core_write_dbg_cfg(struct aries_open_dev *adev, int cluster, int hw_core, u32 val);
u32 aries_core_read_dbg_dep(struct aries_open_dev *adev, int idx, int cluster, int hw_core);
u32 aries_cluster_read_irq(struct aries_open_dev *adev, int cluster);
void aries_cluster_write_irq(struct aries_open_dev *adev, int cluster, u32 val);

bool aries_open_confirm_online(struct aries_open_dev *adev);
void aries_pci_rearm_imask(struct aries_open_dev *adev);
void aries_hw_set_active(struct aries_open_dev *adev, bool enable);
int aries_pci_hw_init(struct aries_open_dev *adev);
void aries_pci_hw_cleanup(struct aries_open_dev *adev);
void aries_pci_sync_irqs(struct aries_open_dev *adev);
void aries_pci_hw_suspend(struct aries_open_dev *adev);
void aries_pci_hw_resume(struct aries_open_dev *adev);
int aries_pci_mmap_bar(struct aries_open_dev *adev, struct file *filp, struct vm_area_struct *vma);
void aries_pci_revoke_mmaps(struct aries_open_dev *adev);
ssize_t aries_pci_bar_rw(struct aries_open_dev *adev, char __user *buf, size_t count,
			 loff_t off, bool write);

/* Telemetry helpers (aries_pci.c) */
u32 aries_tel_fw_version(struct aries_open_dev *adev);
u32 aries_tel_fw_crc(struct aries_open_dev *adev);
int aries_tel_clock_npu(struct aries_open_dev *adev);
int aries_tel_clock_noc(struct aries_open_dev *adev);
int aries_tel_temp_bus(struct aries_open_dev *adev);
int aries_tel_temp_ne(struct aries_open_dev *adev);
int aries_tel_temp_mem(struct aries_open_dev *adev);
int aries_tel_temp_pcie(struct aries_open_dev *adev);
int aries_tel_temp_misc(struct aries_open_dev *adev);
int aries_tel_fan_duty(struct aries_open_dev *adev);
int aries_tel_chip_id(struct aries_open_dev *adev);
int aries_tel_set_extra_pmic(struct aries_open_dev *adev, int pmic_id);
int aries_tel_get_extra_pmic(struct aries_open_dev *adev);
int aries_tel_power(struct aries_open_dev *adev, enum aries_power_metric metric, bool extra);

/* aries_dma.c */
void aries_dma_init(struct aries_open_dev *adev);
u64 aries_dma_max_single_bytes(void);
int aries_dma_stop_all(struct aries_open_dev *adev);
void aries_dma_wake_all(struct aries_open_dev *adev);
void aries_dma_drain_graveyard(struct aries_open_dev *adev);
void aries_dma_irq_notify(struct aries_open_dev *adev, u32 istatus_host);
int aries_dma_alloc_user(struct aries_open_file *afp, const aries_dma_memory *req);
int aries_dma_free_user(struct aries_open_file *afp, const aries_dma_memory *req);
void aries_dma_free_all_user(struct aries_open_file *afp);
int aries_dma_exec_job(struct aries_open_file *afp, const aries_dma_job *job,
		       bool force_poll, bool force_irq, u32 poll_timeout_us);
ssize_t aries_dma_direct_rw(struct aries_open_file *afp, char __user *buf, size_t count,
			    loff_t off, enum dma_data_direction dir);

/* aries_mm.c */
int aries_mm_init(struct aries_open_dev *adev);
void aries_mm_destroy(struct aries_open_dev *adev);
int aries_mm_alloc(struct aries_open_dev *adev, struct aries_open_file *afp, aries_memory *req);
int aries_mm_free(struct aries_open_dev *adev, struct aries_open_file *afp, u64 addr);
void aries_mm_free_all(struct aries_open_dev *adev, struct aries_open_file *afp);
void aries_mm_stats(struct aries_open_dev *adev, u64 *total_bytes, u64 *free_bytes);

/* aries_core.c */
int aries_core_init(struct aries_open_dev *adev);
void aries_core_destroy(struct aries_open_dev *adev);
void aries_core_wake_all(struct aries_open_dev *adev);
int aries_core_irq_notify(struct aries_open_dev *adev);
void aries_core_flush_ts_locked(struct aries_open_dev *adev);
long aries_core_lock(struct aries_open_dev *adev,
		     struct aries_core_selection_with_mode *req,
		     struct aries_open_file *afp);
long aries_core_unlock(struct aries_open_dev *adev,
		       const struct aries_core_selection *sel,
		       struct aries_open_file *afp);
long aries_core_unlock_all(struct aries_open_dev *adev, struct aries_open_file *afp);
long aries_core_post_infer(struct aries_open_dev *adev,
			   const struct aries_core_selection *sel,
			   struct aries_open_file *afp);
long aries_core_post_infer_cq(struct aries_open_dev *adev,
			      const struct aries_core_selection_with_value *req,
			      struct aries_open_file *afp);
long aries_core_wait_done(struct aries_open_dev *adev,
			  const struct aries_core_selection_with_timeout *req,
			  struct aries_open_file *afp);
long aries_core_submit_batch(struct aries_open_dev *adev,
			     struct aries_open_cq_batch *batch,
			     struct aries_open_file *afp);
void aries_snapshot_capture(struct aries_open_dev *adev, struct aries_open_file *afp);
void aries_snapshot_release(struct aries_open_dev *adev, struct aries_open_file *afp);
int aries_snapshot_read(struct aries_open_dev *adev, struct aries_open_file *afp,
			struct aries_snapshot_result *out);

/* aries_hwmon.c */
extern const struct attribute_group *aries_chip_attr_groups[];
int aries_hwmon_and_sysfs_init(struct aries_open_dev *adev);
void aries_hwmon_and_sysfs_cleanup(struct aries_open_dev *adev);

/* aries_cdev.c */
int aries_cdev_init_state(struct aries_open_dev *adev);
void aries_cdev_destroy_state(struct aries_open_dev *adev);
int aries_cdev_register(struct aries_open_dev *adev, struct class *cls, int major, int minor);
void aries_cdev_unregister(struct aries_open_dev *adev);

#endif /* _ARIES_OPEN_H_ */
