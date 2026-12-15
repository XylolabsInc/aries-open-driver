/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - PLDA SG-DMA & Polled Fast Path
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-15.
 */

#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/errno.h>
#include <linux/highmem.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/processor.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>

#include "aries_compat.h"
#include "aries_open.h"

#define ARIES_DMA_IF_PCI       0x0U
#define ARIES_DMA_IF_AXI_MST0  0x4U

#define ARIES_DMA_SE_LENGTH    BIT(1)
#define ARIES_DMA_SE_ERROR     BIT(3)

#define ARIES_DMA_IRQ_END      BIT(0)
#define ARIES_DMA_IRQ_ERR      BIT(1)
#define ARIES_DMA_IRQ_IF_PCI   0x2U

#define ARIES_DMA_STATUS_ERR_MASK   0x000F0FA8U
#define ARIES_DMA_STATUS_STOPPED    BIT(6)
#define ARIES_DMA_STATUS_LEN_OK     BIT(0)
#define ARIES_DMA_STATUS_EOC_OK     BIT(2)
#define ARIES_DMA_STATUS_OK         (ARIES_DMA_STATUS_LEN_OK | ARIES_DMA_STATUS_EOC_OK)

#define ARIES_DMA_DEFAULT_POLL_US   20000U
#define ARIES_DMA_STOP_TIMEOUT_MS   10U
#define ARIES_DMA_MAX_DESC_BYTES    (16U * 1024U * 1024U)
#define ARIES_DESCS_PER_PAGE        (PAGE_SIZE / sizeof(struct aries_dma_sg_desc))

const struct rhashtable_params aries_dma_rht_params = {
	.key_len = sizeof(u64),
	.key_offset = offsetof(struct aries_dma_ctx, user_ptr),
	.head_offset = offsetof(struct aries_dma_ctx, node),
};

void aries_dma_init(struct aries_open_dev *adev)
{
	int c;

	atomic_set(&adev->tx_rr, 0);
	atomic_set(&adev->rx_rr, 0);
	atomic_set(&adev->dma_dead, 0);
	atomic_set(&adev->dma_quarantined, 0);
	adev->dma_reset_verified = false;
	atomic64_set(&adev->total_pinned_bytes, 0);
	mutex_init(&adev->graveyard_lock);
	INIT_LIST_HEAD(&adev->dma_graveyard);

	for (c = 0; c < ARIES_DMA_CHAN_MAX; c++) {
		mutex_init(&adev->dma_chans[c].lock);
		init_waitqueue_head(&adev->dma_chans[c].waitq);
		adev->dma_chans[c].state = ARIES_DMA_STATE_READY;
	}
}

void aries_dma_wake_all(struct aries_open_dev *adev)
{
	int c;

	for (c = 0; c < ARIES_DMA_CHAN_MAX; c++)
		wake_up_interruptible_all(&adev->dma_chans[c].waitq);
}

static enum aries_dma_chan pick_dma_chan(struct aries_open_dev *adev, enum dma_data_direction dir)
{
	if (dir == DMA_TO_DEVICE)
		return (enum aries_dma_chan)((atomic_inc_return(&adev->tx_rr) & 1) * 2 +
					     ARIES_DMA_CHAN_0);
	return (enum aries_dma_chan)((atomic_inc_return(&adev->rx_rr) & 1) * 2 +
				     ARIES_DMA_CHAN_1);
}

void aries_dma_irq_notify(struct aries_open_dev *adev, u32 istatus_host)
{
	u32 err_bits = istatus_host >> 8;
	int c;

	for (c = 0; c < ARIES_DMA_CHAN_MAX; c++) {
		u32 mask = BIT(c);

		if (err_bits & mask) {
			WRITE_ONCE(adev->dma_chans[c].state, ARIES_DMA_STATE_ERR);
			wake_up_interruptible(&adev->dma_chans[c].waitq);
		} else if (istatus_host & mask) {
			WRITE_ONCE(adev->dma_chans[c].state, ARIES_DMA_STATE_OK);
			wake_up_interruptible(&adev->dma_chans[c].waitq);
		}
	}
}

static bool is_l2sram_overlap(u64 addr, u64 size)
{
	u64 end;

	if (size == 0 || addr + size < addr)
		return true;
	end = addr + size;
	if (addr < ARIES_L2SRAM0_END && end > ARIES_L2SRAM0_START)
		return true;
	if (addr < ARIES_L2SRAM1_END && end > ARIES_L2SRAM1_START)
		return true;
	return false;
}

enum dma_stop_reason {
	DMA_CHECK_IDLE,
	DMA_COMPLETED,
	DMA_ABORT,
};

/* A submitted abort needs a fresh STOPPED even if enable already reads zero. */
static int dma_chan_stop(struct aries_open_dev *adev, enum aries_dma_chan chan,
			 enum dma_stop_reason reason, u32 stale)
{
	void __iomem *base;
	ktime_t deadline;
	u32 ctrl, status;
	bool was_running;
	int iter = 0;

	if (!adev->bar_dma || !aries_open_pci_online(adev->pdev))
		return -ENODEV;

	base = adev->bar_dma + (ARIES_BREG_DMA_BASE + chan * 16) * 4;
	ctrl = ioread32(base + ARIES_DREG_CONTROL * 4);
	if (ctrl == U32_MAX)
		return -ENODEV;

	was_running = ctrl & BIT(0);
	if (was_running) {
		if (reason == DMA_CHECK_IDLE) {
			reason = DMA_ABORT;
			stale = ioread32(base + ARIES_DREG_STATUS * 4);
			if (stale == U32_MAX)
				return -ENODEV;
		}
		iowrite32(ctrl & ~BIT(0), base + ARIES_DREG_CONTROL * 4);
	}

	deadline = ktime_add_ms(ktime_get(), ARIES_DMA_STOP_TIMEOUT_MS);
	for (;;) {
		ctrl = ioread32(base + ARIES_DREG_CONTROL * 4);
		status = ioread32(base + ARIES_DREG_STATUS * 4);
		if (status == U32_MAX || ctrl == U32_MAX)
			return -ENODEV;
		stale &= status;
		if (!(ctrl & BIT(0))) {
			if (status & ARIES_DMA_STATUS_STOPPED & ~stale)
				return 0;
			if (reason != DMA_ABORT && ((status & ARIES_DMA_STATUS_OK) ||
						    (!was_running && !status)))
				return 0;
		}
		if (ktime_after(ktime_get(), deadline))
			break;
		if (iter++ < 20)
			udelay(5);
		else
			usleep_range(50, 100);
	}

	return -EIO;
}

static void dma_mark_dead(struct aries_open_dev *adev, enum aries_dma_chan chan, u32 status)
{
	atomic_set(&adev->dma_quarantined, 1);
	if (atomic_xchg(&adev->dma_dead, 1) == 0) {
		pci_clear_master(adev->pdev);
		dev_err(&adev->pdev->dev,
			"DMA ch%d failed to quiesce (status=0x%08x); bus mastering disabled\n",
			chan, status);
	}
}

int aries_dma_stop_all(struct aries_open_dev *adev)
{
	int c, ret = 0;

	for (c = 0; c < ARIES_DMA_CHAN_MAX; c++) {
		int r = dma_chan_stop(adev, (enum aries_dma_chan)c, DMA_CHECK_IDLE, 0);

		if (r < 0) {
			/* A disconnected function cannot pass a probe or reset check. */
			if (!aries_pci_disconnected(adev->pdev))
				dma_mark_dead(adev, (enum aries_dma_chan)c, 0);
			ret = r;
		}
	}
	return ret;
}

static unsigned int count_total_descs(struct sg_table *sgt, int nents, u64 *total_bytes_out)
{
	struct scatterlist *sg;
	unsigned int total = 0;
	u64 bytes = 0;
	int i;

	for_each_sg(sgt->sgl, sg, nents, i) {
		unsigned int len = sg_dma_len(sg);

		bytes += len;
		if (len == 0)
			continue;
		total += (len + ARIES_DMA_MAX_DESC_BYTES - 1U) / ARIES_DMA_MAX_DESC_BYTES;
	}
	if (total_bytes_out)
		*total_bytes_out = bytes;
	return total;
}

static inline struct aries_dma_sg_desc *desc_at(struct aries_dma_desc_page *pages, unsigned int idx)
{
	return &pages[idx / ARIES_DESCS_PER_PAGE].descs[idx % ARIES_DESCS_PER_PAGE];
}

static inline dma_addr_t desc_daddr_at(struct aries_dma_desc_page *pages, unsigned int idx)
{
	return pages[idx / ARIES_DESCS_PER_PAGE].daddr +
	       (dma_addr_t)((idx % ARIES_DESCS_PER_PAGE) * sizeof(struct aries_dma_sg_desc));
}

static void fill_desc(struct aries_dma_sg_desc *d, u64 sg_addr, u64 next_addr,
		      u32 ctrl_val, bool eoc)
{
	u64 next_word = (next_addr & 0xFFFFFFE0ULL) | 0x12ULL | (eoc ? 1ULL : 0ULL);

	d->status = 0;
	d->control = cpu_to_le32(ctrl_val);
	d->src_l = cpu_to_le32((u32)(sg_addr & 0xFFFFFFFFULL));
	d->src_h = cpu_to_le32((u32)(sg_addr >> 32));
	d->dst_l = cpu_to_le32((u32)(sg_addr & 0xFFFFFFFFULL));
	d->dst_h = cpu_to_le32((u32)(sg_addr >> 32));
	d->next_l = cpu_to_le32((u32)next_word);
	d->next_h = cpu_to_le32((u32)(next_addr >> 32));
}

static void free_desc_pages(struct pci_dev *pdev, struct aries_dma_desc_page *pages,
			    unsigned int nr_pages)
{
	unsigned int i;

	if (!pages)
		return;
	for (i = 0; i < nr_pages; i++) {
		if (pages[i].descs)
			dma_free_coherent(&pdev->dev, PAGE_SIZE, pages[i].descs, pages[i].daddr);
	}
	kvfree(pages);
}

static int alloc_and_build_descs(struct pci_dev *pdev, struct sg_table *sgt, int nents,
				 struct aries_sg_mapping *map)
{
	struct scatterlist *sg;
	u64 total_bytes = 0;
	unsigned int total_descs, nr_desc_pages, i, di = 0;
	int si;

	total_descs = count_total_descs(sgt, nents, &total_bytes);
	if (total_descs == 0 || total_bytes == 0 || total_bytes > U32_MAX)
		return -EINVAL;

	nr_desc_pages = DIV_ROUND_UP(total_descs, ARIES_DESCS_PER_PAGE);
	map->desc_pages = kvcalloc(nr_desc_pages, sizeof(*map->desc_pages), GFP_KERNEL);
	if (!map->desc_pages)
		return -ENOMEM;

	for (i = 0; i < nr_desc_pages; i++) {
		map->desc_pages[i].descs = dma_alloc_coherent(&pdev->dev, PAGE_SIZE,
							      &map->desc_pages[i].daddr,
							      GFP_KERNEL);
		if (!map->desc_pages[i].descs) {
			free_desc_pages(pdev, map->desc_pages, i);
			map->desc_pages = NULL;
			return -ENOMEM;
		}
	}

	for_each_sg(sgt->sgl, sg, nents, si) {
		unsigned int len = sg_dma_len(sg);
		unsigned int full_chunks = len >> 24;
		unsigned int rem = len & 0x00FFFFFFU;
		unsigned int ci;

		for (ci = 0; ci < full_chunks; ci++) {
			u64 addr = (u64)sg_dma_address(sg) + ((u64)ci << 24);
			bool eoc = (di + 1 == total_descs);
			u64 next = eoc ? 0 : (u64)desc_daddr_at(map->desc_pages, di + 1);

			fill_desc(desc_at(map->desc_pages, di), addr, next, 0, eoc);
			di++;
		}
		if (rem) {
			u64 addr = (u64)sg_dma_address(sg) + ((u64)full_chunks << 24);
			bool eoc = (di + 1 == total_descs);
			u64 next = eoc ? 0 : (u64)desc_daddr_at(map->desc_pages, di + 1);

			fill_desc(desc_at(map->desc_pages, di), addr, next, rem << 8, eoc);
			di++;
		}
		if (sg_is_last(sg))
			break;
	}

	dma_wmb();
	map->nr_desc_pages = nr_desc_pages;
	map->nr_descs = total_descs;
	map->first_desc_daddr = map->desc_pages[0].daddr;
	map->mapped_bytes = total_bytes;
	return 0;
}

u64 aries_dma_max_single_bytes(void)
{
	unsigned long cfg = READ_ONCE(aries_max_dma_bytes);

	if (cfg == 0)
		cfg = ARIES_DMA_MAX_XFER_DEFAULT;
	if (cfg < PAGE_SIZE)
		cfg = PAGE_SIZE;
	if (cfg > ARIES_DMA_MAX_XFER_HARD)
		cfg = ARIES_DMA_MAX_XFER_HARD;
	return (u64)cfg;
}

static u64 max_single_dma_bytes(void)
{
	return aries_dma_max_single_bytes();
}

static u64 max_global_pinned_bytes(void)
{
	u64 quarter_ram = ((u64)totalram_pages() * (u64)PAGE_SIZE) / 4ULL;

	return max_t(u64, quarter_ram, ARIES_DMA_MAX_XFER_DEFAULT);
}

static int reserve_pin_quota(struct aries_open_file *afp, u64 bytes)
{
	struct aries_open_dev *adev = afp->adev;
	u64 fd_after, glob_after;

	if (bytes == 0 || bytes > max_single_dma_bytes())
		return -EINVAL;

	fd_after = (u64)atomic64_add_return((s64)bytes, &afp->pinned_bytes);
	if (fd_after > ARIES_DMA_MAX_FD_PINNED) {
		atomic64_sub((s64)bytes, &afp->pinned_bytes);
		return -ENOMEM;
	}

	glob_after = (u64)atomic64_add_return((s64)bytes, &adev->total_pinned_bytes);
	if (glob_after > max_global_pinned_bytes()) {
		atomic64_sub((s64)bytes, &adev->total_pinned_bytes);
		atomic64_sub((s64)bytes, &afp->pinned_bytes);
		return -ENOMEM;
	}
	return 0;
}

static void release_pin_quota(struct aries_open_file *afp, struct aries_open_dev *adev, u64 bytes)
{
	if (afp)
		atomic64_sub((s64)bytes, &afp->pinned_bytes);
	if (adev)
		atomic64_sub((s64)bytes, &adev->total_pinned_bytes);
}

static int map_user_sg(struct aries_open_dev *adev, u64 user_addr, size_t size,
		       enum dma_data_direction dir, unsigned int gup_flags,
		       struct aries_sg_mapping *map)
{
	struct pci_dev *pdev = adev->pdev;
	unsigned long start = (unsigned long)user_addr;
	unsigned long end = start + size;
	unsigned long nr_pages_ul;
	unsigned int nr_pages;
	struct page **pages;
	struct mm_struct *mm = current->mm;
	int pinned, mapped, ret;

	memset(map, 0, sizeof(*map));
	INIT_LIST_HEAD(&map->graveyard_node);

	if (!mm || size == 0 || end < start || size > max_single_dma_bytes())
		return -EINVAL;

	nr_pages_ul = (ALIGN(end, PAGE_SIZE) - (start & PAGE_MASK)) >> PAGE_SHIFT;
	if (nr_pages_ul == 0 || nr_pages_ul > (unsigned long)(INT_MAX / sizeof(*pages)))
		return -EINVAL;
	nr_pages = (unsigned int)nr_pages_ul;

	ret = account_locked_vm(mm, nr_pages_ul, true);
	if (ret < 0)
		return ret;
	mmgrab(mm);

	pages = kvcalloc(nr_pages, sizeof(*pages), GFP_KERNEL);
	if (!pages) {
		ret = -ENOMEM;
		goto err_unaccount;
	}

	pinned = pin_user_pages_fast(start, (int)nr_pages, gup_flags | FOLL_LONGTERM, pages);
	if (pinned < 0) {
		ret = pinned;
		goto err_pages;
	}
	if ((unsigned int)pinned != nr_pages) {
		unpin_user_pages_dirty_lock(pages, (unsigned long)pinned, false);
		ret = -EFAULT;
		goto err_pages;
	}

	ret = sg_alloc_table_from_pages_segment(&map->sgt, pages, nr_pages,
						(unsigned int)(start & ~PAGE_MASK),
						size, adev->dma_max_seg, GFP_KERNEL);
	if (ret < 0)
		goto err_unpin;

	mapped = dma_map_sg(&pdev->dev, map->sgt.sgl, (int)map->sgt.nents, dir);
	if (mapped == 0) {
		ret = -EFAULT;
		goto err_sgt;
	}

	ret = alloc_and_build_descs(pdev, &map->sgt, mapped, map);
	if (ret < 0)
		goto err_unmap;

	if (map->mapped_bytes != (u64)size) {
		ret = -EIO;
		goto err_descs;
	}

	map->pages = pages;
	map->nr_pages = nr_pages;
	map->dir = dir;
	map->mm = mm;
	map->pdev = pdev;
	return 0;

err_descs:
	free_desc_pages(pdev, map->desc_pages, map->nr_desc_pages);
	map->desc_pages = NULL;
err_unmap:
	dma_unmap_sg(&pdev->dev, map->sgt.sgl, (int)map->sgt.nents, dir);
err_sgt:
	sg_free_table(&map->sgt);
err_unpin:
	unpin_user_pages_dirty_lock(pages, nr_pages, false);
err_pages:
	kvfree(pages);
err_unaccount:
	account_locked_vm(mm, nr_pages_ul, false);
	mmdrop(mm);
	return ret;
}

static void unmap_user_sg(struct aries_sg_mapping *map)
{
	if (!map->pages)
		return;

	free_desc_pages(map->pdev, map->desc_pages, map->nr_desc_pages);
	map->desc_pages = NULL;
	dma_unmap_sg(&map->pdev->dev, map->sgt.sgl, (int)map->sgt.nents, map->dir);
	sg_free_table(&map->sgt);
	unpin_user_pages_dirty_lock(map->pages, map->nr_pages, map->dir != DMA_TO_DEVICE);
	kvfree(map->pages);
	map->pages = NULL;

	if (map->mm) {
		account_locked_vm(map->mm, map->nr_pages, false);
		mmdrop(map->mm);
		map->mm = NULL;
	}
}

static void quarantine_mapping(struct aries_open_dev *adev, struct aries_sg_mapping *map)
{
	struct aries_sg_mapping *q = kmalloc(sizeof(*q), GFP_KERNEL);

	atomic_set(&adev->dma_quarantined, 1);
	if (!q) {
		dev_err(&adev->pdev->dev, "OOM quarantining active DMA mapping; intentionally leaking\n");
		return;
	}
	*q = *map;
	INIT_LIST_HEAD(&q->graveyard_node);
	memset(map, 0, sizeof(*map));

	mutex_lock(&adev->graveyard_lock);
	list_add_tail(&q->graveyard_node, &adev->dma_graveyard);
	mutex_unlock(&adev->graveyard_lock);
}

void aries_dma_drain_graveyard(struct aries_open_dev *adev)
{
	struct aries_sg_mapping *q, *tmp;

	mutex_lock(&adev->graveyard_lock);
	list_for_each_entry_safe(q, tmp, &adev->dma_graveyard, graveyard_node) {
		list_del(&q->graveyard_node);
		unmap_user_sg(q);
		kfree(q);
	}
	mutex_unlock(&adev->graveyard_lock);
}

static unsigned long dma_irq_timeout_jiffies(size_t size)
{
	/* Base 5 s plus 50 ms per MiB, capped at 60 s */
	unsigned long ms = 5000UL + ((unsigned long)(size >> 20) * 50UL);

	if (ms > 60000UL)
		ms = 60000UL;
	return msecs_to_jiffies(ms);
}

static ssize_t dma_submit(struct aries_open_dev *adev, dma_addr_t src_addr, dma_addr_t dst_addr,
			  u32 xfer_len, enum dma_data_direction dir, bool sg_mode,
			  bool use_poll, u32 poll_timeout_us, bool *stop_failed_out)
{
	enum aries_dma_chan chan;
	u32 ctrl, st, before, stale, irq_mask;
	ssize_t ret;
	int stop_rc;
	bool completed = false;
	static atomic_t r1_probe_logged = ATOMIC_INIT(0);

	*stop_failed_out = false;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (atomic_read(&adev->dma_dead))
		return -EIO;

	chan = pick_dma_chan(adev, dir);
	ret = mutex_lock_interruptible(&adev->dma_chans[chan].lock);
	if (ret < 0)
		return ret;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev)) {
		ret = -ENODEV;
		goto out_unlock;
	}
	if (atomic_read(&adev->dma_dead)) {
		ret = -EIO;
		goto out_unlock;
	}

	/* Do not expose new descriptor addresses to a previous transfer. */
	ctrl = aries_dreg_read(adev, chan, ARIES_DREG_CONTROL);
	if (ctrl == 0xFFFFFFFFU) {
		ret = -ENODEV;
		goto out_unlock;
	}
	if (ctrl & BIT(0)) {
		stop_rc = dma_chan_stop(adev, chan, DMA_CHECK_IDLE, 0);
		if (stop_rc < 0) {
			dma_mark_dead(adev, chan, aries_dreg_read(adev, chan, ARIES_DREG_STATUS));
			ret = -EIO;
			goto out_unlock;
		}
		ctrl = aries_dreg_read(adev, chan, ARIES_DREG_CONTROL);
		if (ctrl == 0xFFFFFFFFU) {
			ret = -ENODEV;
			goto out_unlock;
		}
	}

	before = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);
	if (before == U32_MAX) {
		ret = -ENODEV;
		goto out_unlock;
	}
	irq_mask = BIT(chan) | BIT(chan + 8);
	aries_breg_write(adev, irq_mask, ARIES_BREG_ISTATUS_HOST);
	/*
	 * If DONE is latched, a short transfer may finish before we see it
	 * clear. Flush the W1C and drain handlers that sampled the old IRQ
	 * before using a new IRQ as independent completion evidence.
	 */
	if (before & ARIES_DMA_STATUS_OK) {
		u32 pending = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);

		if (pending & irq_mask) {
			ret = pending == U32_MAX ? -ENODEV : -EIO;
			goto out_unlock;
		}
		synchronize_irq(pci_irq_vector(adev->pdev, adev->irq_vectors >= 32 ? chan : 0));
		if (adev->irq_vectors >= 32)
			synchronize_irq(pci_irq_vector(adev->pdev, chan + 8));
	}
	if (atomic_read(&adev->removing) || atomic_read(&adev->dma_dead)) {
		ret = atomic_read(&adev->removing) ? -ENODEV : -EIO;
		goto out_unlock;
	}
	WRITE_ONCE(adev->dma_chans[chan].state, ARIES_DMA_STATE_READY);

	aries_dreg_write(adev, lower_32_bits(src_addr), chan, ARIES_DREG_SRC_ADDR_L);
	aries_dreg_write(adev, upper_32_bits(src_addr), chan, ARIES_DREG_SRC_ADDR_H);
	aries_dreg_write(adev, lower_32_bits(dst_addr), chan, ARIES_DREG_DST_ADDR_L);
	aries_dreg_write(adev, upper_32_bits(dst_addr), chan, ARIES_DREG_DST_ADDR_H);

	if (dir == DMA_TO_DEVICE) {
		aries_dreg_write(adev, ARIES_DMA_IF_PCI, chan, ARIES_DREG_SRC_PARAM);
		aries_dreg_write(adev, ARIES_DMA_IF_AXI_MST0, chan, ARIES_DREG_DST_PARAM);
	} else {
		aries_dreg_write(adev, ARIES_DMA_IF_AXI_MST0, chan, ARIES_DREG_SRC_PARAM);
		aries_dreg_write(adev, ARIES_DMA_IF_PCI, chan, ARIES_DREG_DST_PARAM);
	}

	ctrl &= ~0x00003FFFU;
	if (sg_mode) {
		ctrl &= ~0x1F000008U;
		ctrl |= BIT((dir == DMA_TO_DEVICE) ? 24 : 25);
		ctrl |= BIT(3);
	}

	ctrl |= BIT(0);
	ctrl |= (ARIES_DMA_SE_LENGTH | ARIES_DMA_SE_ERROR) << 4;
	if (!use_poll || (before & ARIES_DMA_STATUS_OK)) {
		ctrl |= (ARIES_DMA_IRQ_END | ARIES_DMA_IRQ_ERR) << 8;
		ctrl |= (ARIES_DMA_IRQ_IF_PCI << 12);
	}

	aries_dreg_write(adev, xfer_len, chan, ARIES_DREG_LENGTH);
	aries_dreg_write(adev, ctrl, chan, ARIES_DREG_CONTROL);
	st = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);
	/* Only bits observed continuously since before enable are stale. */
	stale = before & st;
	if (st == U32_MAX) {
		ret = -ENODEV;
		goto out_stop;
	}

	/* R1 one-shot silicon telemetry: verify DREG_STATUS clears on >= 1 MiB IRQ start */
	if (!use_poll && xfer_len >= (1U << 20) && atomic_cmpxchg(&r1_probe_logged, 0, 1) == 0) {
		u32 inflight_ctl = aries_dreg_read(adev, chan, ARIES_DREG_CONTROL);
		u32 inflight_prc = aries_dreg_read(adev, chan, ARIES_DREG_PRC_LENGTH);

		dev_info(&adev->pdev->dev,
			 "DMA R1 inflight check ch%d len=%u: st=0x%08x ctl=0x%08x prc=%u before=0x%08x\n",
			 chan, xfer_len, st, inflight_ctl, inflight_prc, before);
	}

	if (use_poll) {
		u32 budget_us = poll_timeout_us ? min(poll_timeout_us, ARIES_DMA_MAX_POLL_US) :
						  ARIES_DMA_DEFAULT_POLL_US;
		ktime_t start_kt = ktime_get();
		ktime_t deadline = ktime_add_us(start_kt, budget_us);

		for (;;) {
			if (atomic_read(&adev->removing)) {
				ret = -ENODEV;
				goto out_stop;
			}
			if (st == 0xFFFFFFFFU) {
				ret = -ENODEV;
				goto out_stop;
			}
			if ((st & ARIES_DMA_STATUS_ERR_MASK) ||
			    READ_ONCE(adev->dma_chans[chan].state) == ARIES_DMA_STATE_ERR) {
				ret = -EIO;
				goto out_stop;
			}
			stale &= st;
			if ((st & ARIES_DMA_STATUS_OK) &&
			    ((st & ARIES_DMA_STATUS_OK & ~stale) ||
			     READ_ONCE(adev->dma_chans[chan].state) == ARIES_DMA_STATE_OK)) {
				aries_breg_write(adev, irq_mask, ARIES_BREG_ISTATUS_HOST);
				completed = true;
				ret = (ssize_t)xfer_len;
				goto out_stop;
			}
			if (st & ARIES_DMA_STATUS_STOPPED & ~stale) {
				ret = -EIO;
				goto out_stop;
			}
			if (signal_pending(current)) {
				ret = -ERESTARTSYS;
				goto out_stop;
			}
			if (ktime_after(ktime_get(), deadline)) {
				ret = -ETIMEDOUT;
				goto out_stop;
			}
			if (ktime_us_delta(ktime_get(), start_kt) < 50)
				cpu_relax();
			else if (ktime_us_delta(ktime_get(), start_kt) < 500)
				cond_resched();
			else
				usleep_range(20, 50);
			st = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);
		}
	} else {
		long rem = wait_event_interruptible_timeout(
			adev->dma_chans[chan].waitq,
			READ_ONCE(adev->dma_chans[chan].state) != ARIES_DMA_STATE_READY ||
			atomic_read(&adev->removing),
			dma_irq_timeout_jiffies(xfer_len));

		if (rem == 0) {
			dev_warn_ratelimited(&adev->pdev->dev,
					     "DMA IRQ timeout ch%d len=%u st=0x%08x ctl=0x%08x prc=%u ist=0x%08x imask=0x%08x\n",
					     chan, xfer_len,
					     aries_dreg_read(adev, chan, ARIES_DREG_STATUS),
					     aries_dreg_read(adev, chan, ARIES_DREG_CONTROL),
					     aries_dreg_read(adev, chan, ARIES_DREG_PRC_LENGTH),
					     aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST),
					     aries_breg_read(adev, ARIES_BREG_IMASK_HOST));
			ret = -ETIMEDOUT;
			goto out_stop;
		}
		if (rem < 0) {
			ret = rem;
			goto out_stop;
		}
		if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev)) {
			ret = -ENODEV;
			goto out_stop;
		}

		/* Confirm completion directly from DREG_STATUS before trusting state */
		st = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);
		if (st == 0xFFFFFFFFU) {
			ret = -ENODEV;
			goto out_stop;
		}
		stale &= st;
		if (READ_ONCE(adev->dma_chans[chan].state) == ARIES_DMA_STATE_OK &&
		    (st & ARIES_DMA_STATUS_OK) &&
		    !(st & ARIES_DMA_STATUS_ERR_MASK)) {
			completed = true;
			ret = (ssize_t)xfer_len;
		} else {
			ret = -EIO;
		}
	}

out_stop:
	stop_rc = dma_chan_stop(adev, chan, completed ? DMA_COMPLETED : DMA_ABORT, stale);
	if (stop_rc < 0 && !(stop_rc == -ENODEV && aries_pci_disconnected(adev->pdev))) {
		u32 cur_st = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);

		dma_mark_dead(adev, chan, cur_st);
		*stop_failed_out = true;
		ret = (stop_rc == -ENODEV) ? -ENODEV : -EIO;
	}

out_unlock:
	mutex_unlock(&adev->dma_chans[chan].lock);
	return ret;
}

static void dma_ctx_release(struct kref *ref)
{
	struct aries_dma_ctx *ctx = container_of(ref, struct aries_dma_ctx, refcount);

	release_pin_quota(ctx->owner, ctx->adev, ctx->byte_size);
	if (ctx->quarantined)
		quarantine_mapping(ctx->adev, &ctx->map);
	else
		unmap_user_sg(&ctx->map);
	kfree_rcu(ctx, rcu);
}

int aries_dma_alloc_user(struct aries_open_file *afp, const aries_dma_memory *req)
{
	struct aries_dma_ctx *ctx;
	enum dma_data_direction dir = (enum dma_data_direction)req->direction;
	int ret;

	ret = reserve_pin_quota(afp, req->byte_size);
	if (ret < 0)
		return ret;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx) {
		release_pin_quota(afp, afp->adev, req->byte_size);
		return -ENOMEM;
	}

	ret = map_user_sg(afp->adev, req->user_ptr, (size_t)req->byte_size,
			  dir, (dir == DMA_TO_DEVICE) ? 0 : FOLL_WRITE, &ctx->map);
	if (ret < 0) {
		kfree(ctx);
		release_pin_quota(afp, afp->adev, req->byte_size);
		return ret;
	}

	ctx->adev = afp->adev;
	ctx->owner = afp;
	ctx->user_ptr = req->user_ptr;
	ctx->byte_size = req->byte_size;
	ctx->dir = dir;
	atomic_set(&ctx->busy, 0);
	ctx->quarantined = false;
	kref_init(&ctx->refcount);

	ret = rhashtable_lookup_insert_fast(&afp->dma_ctxs, &ctx->node, aries_dma_rht_params);
	if (ret < 0) {
		kref_put(&ctx->refcount, dma_ctx_release);
		return ret;
	}
	return 0;
}

int aries_dma_free_user(struct aries_open_file *afp, const aries_dma_memory *req)
{
	struct aries_dma_ctx *ctx;
	int ret;

	rcu_read_lock();
	ctx = rhashtable_lookup_fast(&afp->dma_ctxs, &req->user_ptr, aries_dma_rht_params);
	if (!ctx) {
		rcu_read_unlock();
		return -EINVAL;
	}
	ret = rhashtable_remove_fast(&afp->dma_ctxs, &ctx->node, aries_dma_rht_params);
	rcu_read_unlock();

	if (ret)
		return -EINVAL;

	kref_put(&ctx->refcount, dma_ctx_release);
	return 0;
}

static void dma_ctx_free_cb(void *ptr, void *arg)
{
	struct aries_dma_ctx *ctx = ptr;

	(void)arg;
	ctx->owner = NULL; /* fd is closing */
	kref_put(&ctx->refcount, dma_ctx_release);
}

void aries_dma_free_all_user(struct aries_open_file *afp)
{
	if (!afp->dma_ht_init)
		return;
	rhashtable_free_and_destroy(&afp->dma_ctxs, dma_ctx_free_cb, NULL);
	afp->dma_ht_init = false;
}

int aries_dma_exec_job(struct aries_open_file *afp, const aries_dma_job *job,
		       bool force_poll, bool force_irq, u32 poll_timeout_us)
{
	struct aries_open_dev *adev = afp->adev;
	struct aries_dma_ctx *ctx;
	struct aries_sg_mapping *map;
	struct aries_sg_mapping tmp_map;
	bool used_tmp = false;
	bool stop_failed = false;
	enum dma_data_direction dir = (enum dma_data_direction)job->direction;
	enum dma_data_direction sync_dir;
	bool use_poll;
	ssize_t ret;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (atomic_read(&adev->dma_dead))
		return -EIO;
	if (job->byte_size == 0 || job->byte_size > max_single_dma_bytes())
		return -EINVAL;
	if (is_l2sram_overlap(job->phy_addr, job->byte_size))
		return -EINVAL;

	rcu_read_lock();
	ctx = rhashtable_lookup_fast(&afp->dma_ctxs, &job->user_ptr, aries_dma_rht_params);
	if (!ctx || !kref_get_unless_zero(&ctx->refcount)) {
		rcu_read_unlock();
		return -EINVAL;
	}
	rcu_read_unlock();

	if (atomic_cmpxchg(&ctx->busy, 0, 1) != 0) {
		kref_put(&ctx->refcount, dma_ctx_release);
		return -EBUSY;
	}

	if (ctx->quarantined) {
		ret = -EIO;
		goto out_put;
	}
	if (ctx->dir != DMA_BIDIRECTIONAL && ctx->dir != dir) {
		ret = -EINVAL;
		goto out_put;
	}
	if ((u64)job->byte_offset > ctx->byte_size ||
	    job->byte_size > ctx->byte_size - (u64)job->byte_offset) {
		ret = -EINVAL;
		goto out_put;
	}

	if (job->byte_size != ctx->byte_size || job->byte_offset != 0) {
		ret = reserve_pin_quota(afp, job->byte_size);
		if (ret < 0)
			goto out_put;
		ret = map_user_sg(adev, job->user_ptr + (u64)job->byte_offset,
				  (size_t)job->byte_size, dir,
				  (dir == DMA_TO_DEVICE) ? 0 : FOLL_WRITE, &tmp_map);
		if (ret < 0) {
			release_pin_quota(afp, adev, job->byte_size);
			goto out_put;
		}
		map = &tmp_map;
		sync_dir = dir;
		used_tmp = true;
	} else {
		unsigned int i;

		map = &ctx->map;
		sync_dir = ctx->dir;
		for (i = 0; i < map->nr_descs; i++)
			desc_at(map->desc_pages, i)->status = 0;
		dma_wmb();
	}

	/* Only allow polled DMA up to aries_poll_dma_threshold */
	use_poll = !force_irq && aries_poll_dma_threshold > 0 &&
		   map->mapped_bytes <= (u64)aries_poll_dma_threshold &&
		   (force_poll || map->mapped_bytes <= (u64)aries_poll_dma_threshold);

	dma_sync_sg_for_device(&adev->pdev->dev, map->sgt.sgl, (int)map->sgt.nents, sync_dir);
	if (dir == DMA_FROM_DEVICE) {
		ret = dma_submit(adev, (dma_addr_t)job->phy_addr, map->first_desc_daddr,
				 (u32)map->mapped_bytes, dir, true, use_poll,
				 poll_timeout_us, &stop_failed);
	} else {
		ret = dma_submit(adev, map->first_desc_daddr, (dma_addr_t)job->phy_addr,
				 (u32)map->mapped_bytes, dir, true, use_poll,
				 poll_timeout_us, &stop_failed);
	}
	if (!stop_failed)
		dma_sync_sg_for_cpu(&adev->pdev->dev, map->sgt.sgl, (int)map->sgt.nents, sync_dir);

	if (used_tmp) {
		release_pin_quota(afp, adev, job->byte_size);
		if (stop_failed)
			quarantine_mapping(adev, &tmp_map);
		else
			unmap_user_sg(&tmp_map);
	} else if (stop_failed) {
		atomic_set(&adev->dma_quarantined, 1);
		ctx->quarantined = true;
	}

out_put:
	atomic_set(&ctx->busy, 0);
	kref_put(&ctx->refcount, dma_ctx_release);
	return ret < 0 ? (int)ret : 0;
}

ssize_t aries_dma_direct_rw(struct aries_open_file *afp, char __user *buf, size_t count,
			    loff_t off, enum dma_data_direction dir)
{
	struct aries_open_dev *adev = afp->adev;
	struct aries_sg_mapping map;
	bool use_poll;
	bool stop_failed = false;
	ssize_t ret;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return -ENODEV;
	if (atomic_read(&adev->dma_dead))
		return -EIO;
	if (off < 0 || is_l2sram_overlap((u64)off, (u64)count))
		return -EINVAL;

	ret = reserve_pin_quota(afp, (u64)count);
	if (ret < 0)
		return ret;

	ret = map_user_sg(adev, (u64)(uintptr_t)buf, count, dir,
			  dir == DMA_FROM_DEVICE ? FOLL_WRITE : 0, &map);
	if (ret < 0) {
		release_pin_quota(afp, adev, (u64)count);
		return ret;
	}

	use_poll = (aries_poll_dma_threshold > 0 && map.mapped_bytes <= (u64)aries_poll_dma_threshold);

	dma_sync_sg_for_device(&adev->pdev->dev, map.sgt.sgl, (int)map.sgt.nents, dir);
	if (dir == DMA_FROM_DEVICE)
		ret = dma_submit(adev, (dma_addr_t)off, map.first_desc_daddr,
				 (u32)map.mapped_bytes, dir, true, use_poll,
				 ARIES_DMA_DEFAULT_POLL_US, &stop_failed);
	else
		ret = dma_submit(adev, map.first_desc_daddr, (dma_addr_t)off,
				 (u32)map.mapped_bytes, dir, true, use_poll,
				 ARIES_DMA_DEFAULT_POLL_US, &stop_failed);

	release_pin_quota(afp, adev, (u64)count);
	if (stop_failed) {
		quarantine_mapping(adev, &map);
	} else {
		dma_sync_sg_for_cpu(&adev->pdev->dev, map.sgt.sgl, (int)map.sgt.nents, dir);
		unmap_user_sg(&map);
	}
	return ret;
}
