/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - PLDA SG-DMA & Polled Fast Path
 *
 * Copyright (c) 2026 Jiyong Youn (Xylolabs Inc.)
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-14.
 */

#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/errno.h>
#include <linux/highmem.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/processor.h>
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

#define ARIES_DMA_STATUS_DONE_MASK  0x000000FFU
#define ARIES_DMA_STATUS_ERR_MASK   0x000F0FA8U
#define ARIES_DMA_STATUS_STOPPED    BIT(6)
#define ARIES_DMA_STATUS_LEN_OK     BIT(0)
#define ARIES_DMA_STATUS_EOC_OK     BIT(2)

#define ARIES_DMA_DEFAULT_POLL_US   20000U
#define ARIES_DMA_MAX_DESC_BYTES    (16U * 1024U * 1024U)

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
	for (c = 0; c < ARIES_DMA_CHAN_MAX; c++) {
		mutex_init(&adev->dma_chans[c].lock);
		init_waitqueue_head(&adev->dma_chans[c].waitq);
		adev->dma_chans[c].state = ARIES_DMA_STATE_READY;
	}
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

		if (istatus_host & mask) {
			WRITE_ONCE(adev->dma_chans[c].state, ARIES_DMA_STATE_OK);
			wake_up_interruptible(&adev->dma_chans[c].waitq);
		} else if (err_bits & mask) {
			WRITE_ONCE(adev->dma_chans[c].state, ARIES_DMA_STATE_ERR);
			wake_up_interruptible(&adev->dma_chans[c].waitq);
		}
	}
}

static int dma_chan_abort(struct aries_open_dev *adev, enum aries_dma_chan chan)
{
	u32 ctrl, status;

	if (!aries_open_pci_online(adev->pdev))
		return -ENODEV;

	ctrl = aries_dreg_read(adev, chan, ARIES_DREG_CONTROL);
	if (ctrl == 0xFFFFFFFFU)
		return -ENODEV;
	if (!(ctrl & BIT(0)))
		return 0;

	ctrl &= ~BIT(0);
	aries_dreg_write(adev, ctrl, chan, ARIES_DREG_CONTROL);

	status = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);
	if (status == 0xFFFFFFFFU)
		return -ENODEV;
	if (!(status & ARIES_DMA_STATUS_STOPPED))
		return -EIO;
	if (status & ARIES_DMA_STATUS_ERR_MASK)
		return -EIO;
	return 0;
}

void aries_dma_abort_all(struct aries_open_dev *adev)
{
	int c;

	for (c = 0; c < ARIES_DMA_CHAN_MAX; c++)
		dma_chan_abort(adev, (enum aries_dma_chan)c);
}

static int count_16mb_splits(struct sg_table *sgt, int nents)
{
	struct scatterlist *sg;
	int i, extra = 0;

	for_each_sg(sgt->sgl, sg, nents, i) {
		unsigned int len = sg_dma_len(sg);

		if (len > ARIES_DMA_MAX_DESC_BYTES)
			extra += (int)((len - 1U) >> 24);
	}
	return extra;
}

static void fill_desc(struct aries_dma_sg_desc *d, u64 sg_addr, u64 next_addr, u32 ctrl_val)
{
	d->status = 0;
	d->control = cpu_to_le32(ctrl_val);
	d->src_l = cpu_to_le32((u32)(sg_addr & 0xFFFFFFFFULL));
	d->src_h = cpu_to_le32((u32)(sg_addr >> 32));
	d->dst_l = cpu_to_le32((u32)(sg_addr & 0xFFFFFFFFULL));
	d->dst_h = cpu_to_le32((u32)(sg_addr >> 32));
	/* [31:5] 32B-aligned next addr, [4] ready, [1] abort-on-err */
	d->next_l = cpu_to_le32((u32)((next_addr & 0xFFFFFFE0ULL) | 0x12ULL));
	d->next_h = cpu_to_le32((u32)(next_addr >> 32));
}

static void build_sg_descs(struct sg_table *sgt, int nents, struct aries_dma_sg_desc *descs,
			   dma_addr_t base_daddr)
{
	struct scatterlist *sg;
	int si, di = 0;

	for_each_sg(sgt->sgl, sg, nents, si) {
		unsigned int len = sg_dma_len(sg);
		unsigned int full_chunks = len >> 24;
		unsigned int rem = len & 0x00FFFFFFU;
		unsigned int ci;

		for (ci = 0; ci < full_chunks; ci++) {
			u64 addr = (u64)sg_dma_address(sg) + ((u64)ci << 24);
			u64 next = (u64)base_daddr + sizeof(*descs) * (u64)(di + 1);

			fill_desc(&descs[di], addr, next, 0); /* 0 encodes 16 MiB */
			di++;
		}
		if (rem) {
			u64 addr = (u64)sg_dma_address(sg) + ((u64)full_chunks << 24);
			u64 next = (u64)base_daddr + sizeof(*descs) * (u64)(di + 1);

			fill_desc(&descs[di], addr, next, rem << 8);
			di++;
		}
		if (sg_is_last(sg))
			break;
	}

	if (di > 0)
		descs[di - 1].next_l |= cpu_to_le32(1U); /* End of Chain */

	flush_kernel_vmap_range(descs, (int)(sizeof(*descs) * (size_t)di));
}

static int map_user_sg(struct aries_open_dev *adev, u64 user_addr, size_t size,
		       enum dma_data_direction dir, unsigned int gup_flags,
		       struct aries_sg_mapping *map)
{
	struct pci_dev *pdev = adev->pdev;
	unsigned long start = (unsigned long)user_addr;
	unsigned long end = start + size;
	unsigned int nr_pages;
	struct page **pages;
	int pinned, mapped, ret;
	size_t descs_bytes;

	if (size == 0 || end < start)
		return -EINVAL;

	nr_pages = (unsigned int)((((end + PAGE_SIZE - 1) & PAGE_MASK) - (start & PAGE_MASK)) >>
				  PAGE_SHIFT);
	if (nr_pages == 0)
		return -EINVAL;

	pages = kvcalloc(nr_pages, sizeof(*pages), GFP_KERNEL);
	if (!pages)
		return -ENOMEM;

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

	descs_bytes = PAGE_ALIGN(sizeof(struct aries_dma_sg_desc) *
				 (size_t)(mapped + count_16mb_splits(&map->sgt, mapped)));
	map->descs = dma_alloc_coherent(&pdev->dev, descs_bytes, &map->descs_daddr, GFP_KERNEL);
	if (!map->descs) {
		ret = -ENOMEM;
		goto err_unmap;
	}

	build_sg_descs(&map->sgt, mapped, map->descs, map->descs_daddr);
	map->pages = pages;
	map->descs_size = descs_bytes;
	map->nr_pages = nr_pages;
	return 0;

err_unmap:
	dma_unmap_sg(&pdev->dev, map->sgt.sgl, (int)map->sgt.nents, dir);
err_sgt:
	sg_free_table(&map->sgt);
err_unpin:
	unpin_user_pages_dirty_lock(pages, nr_pages, false);
err_pages:
	kvfree(pages);
	return ret;
}

static void unmap_user_sg(struct pci_dev *pdev, enum dma_data_direction dir,
			  struct aries_sg_mapping *map)
{
	dma_free_coherent(&pdev->dev, map->descs_size, map->descs, map->descs_daddr);
	dma_unmap_sg(&pdev->dev, map->sgt.sgl, (int)map->sgt.nents, dir);
	sg_free_table(&map->sgt);
	unpin_user_pages_dirty_lock(map->pages, map->nr_pages, dir != DMA_TO_DEVICE);
	kvfree(map->pages);
}

static ssize_t dma_submit(struct aries_open_dev *adev, dma_addr_t src_addr, dma_addr_t dst_addr,
			  size_t size, enum dma_data_direction dir, bool sg_mode,
			  bool use_poll, u32 poll_timeout_us)
{
	enum aries_dma_chan chan;
	u32 ctrl;
	ssize_t ret;

	if (!aries_open_pci_online(adev->pdev))
		return -ENODEV;

	chan = pick_dma_chan(adev, dir);
	ret = mutex_lock_interruptible(&adev->dma_chans[chan].lock);
	if (ret < 0)
		return ret;

	if (!aries_open_pci_online(adev->pdev)) {
		ret = -ENODEV;
		goto out_unlock;
	}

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

	ctrl = aries_dreg_read(adev, chan, ARIES_DREG_CONTROL);
	if (ctrl == 0xFFFFFFFFU) {
		ret = -ENODEV;
		goto out_unlock;
	}

	ctrl &= ~0x00003FFFU;
	if (sg_mode) {
		ctrl &= ~0x1F000008U;
		ctrl |= BIT((dir == DMA_TO_DEVICE) ? 24 : 25);
		ctrl |= BIT(3);
	}

	ctrl |= BIT(0);
	ctrl |= (ARIES_DMA_SE_LENGTH | ARIES_DMA_SE_ERROR) << 4;
	if (!use_poll) {
		ctrl |= (ARIES_DMA_IRQ_END | ARIES_DMA_IRQ_ERR) << 8;
		ctrl |= (ARIES_DMA_IRQ_IF_PCI << 12);
	}

	WRITE_ONCE(adev->dma_chans[chan].state, ARIES_DMA_STATE_READY);
	aries_dreg_write(adev, (u32)size, chan, ARIES_DREG_LENGTH);
	aries_dreg_write(adev, ctrl, chan, ARIES_DREG_CONTROL);

	if (use_poll) {
		ktime_t deadline = ktime_add_us(ktime_get(),
						poll_timeout_us ? poll_timeout_us :
								  ARIES_DMA_DEFAULT_POLL_US);
		u32 st;

		for (;;) {
			if (!aries_open_pci_online(adev->pdev)) {
				ret = -ENODEV;
				goto out_unlock;
			}
			st = aries_dreg_read(adev, chan, ARIES_DREG_STATUS);
			if (st == 0xFFFFFFFFU) {
				ret = -ENODEV;
				goto out_unlock;
			}
			if (st & ARIES_DMA_STATUS_DONE_MASK) {
				if (st & ARIES_DMA_STATUS_ERR_MASK) {
					dma_chan_abort(adev, chan);
					ret = -EIO;
					goto out_unlock;
				}
				if (st & (ARIES_DMA_STATUS_LEN_OK | ARIES_DMA_STATUS_EOC_OK)) {
					/* Clear any residual W1C bridge status bit */
					aries_breg_write(adev, BIT(chan) | BIT(chan + 8),
							 ARIES_BREG_ISTATUS_HOST);
					ret = dma_chan_abort(adev, chan);
					if (ret >= 0)
						ret = (ssize_t)size;
					goto out_unlock;
				}
			}
			if (signal_pending(current)) {
				dma_chan_abort(adev, chan);
				ret = -ERESTARTSYS;
				goto out_unlock;
			}
			if (ktime_after(ktime_get(), deadline)) {
				dma_chan_abort(adev, chan);
				ret = -ETIMEDOUT;
				goto out_unlock;
			}
			cpu_relax();
		}
	} else {
		ret = wait_event_interruptible(
			adev->dma_chans[chan].waitq,
			READ_ONCE(adev->dma_chans[chan].state) != ARIES_DMA_STATE_READY ||
			!aries_open_pci_online(adev->pdev));
		if (ret < 0) {
			dma_chan_abort(adev, chan);
			goto out_unlock;
		}
		if (!aries_open_pci_online(adev->pdev)) {
			ret = -ENODEV;
			goto out_unlock;
		}

		ret = dma_chan_abort(adev, chan);
		if (ret < 0)
			goto out_unlock;

		if (READ_ONCE(adev->dma_chans[chan].state) == ARIES_DMA_STATE_OK)
			ret = (ssize_t)size;
		else
			ret = -EIO;
	}

out_unlock:
	mutex_unlock(&adev->dma_chans[chan].lock);
	return ret;
}

static void dma_ctx_release(struct kref *ref)
{
	struct aries_dma_ctx *ctx = container_of(ref, struct aries_dma_ctx, refcount);

	unmap_user_sg(ctx->pdev, ctx->dir, &ctx->map);
	kfree_rcu(ctx, rcu);
}

int aries_dma_alloc_user(struct aries_open_file *afp, const aries_dma_memory *req)
{
	struct aries_dma_ctx *ctx;
	int ret;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ret = map_user_sg(afp->adev, req->user_ptr, (size_t)req->byte_size,
			  (enum dma_data_direction)req->direction, FOLL_WRITE, &ctx->map);
	if (ret < 0) {
		kfree(ctx);
		return ret;
	}

	ctx->pdev = afp->adev->pdev;
	ctx->user_ptr = req->user_ptr;
	ctx->byte_size = req->byte_size;
	ctx->dir = (enum dma_data_direction)req->direction;
	atomic_set(&ctx->busy, 0);
	kref_init(&ctx->refcount);

	ret = rhashtable_insert_fast(&afp->dma_ctxs, &ctx->node, aries_dma_rht_params);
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
	enum dma_data_direction dir = (enum dma_data_direction)job->direction;
	bool use_poll;
	ssize_t ret;

	if (!aries_open_pci_online(adev->pdev))
		return -ENODEV;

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
		ret = map_user_sg(adev, job->user_ptr + (u64)job->byte_offset,
				  (size_t)job->byte_size, dir, FOLL_WRITE, &tmp_map);
		if (ret < 0)
			goto out_put;
		map = &tmp_map;
		used_tmp = true;
	} else {
		map = &ctx->map;
	}

	use_poll = force_poll ||
		   (!force_irq && aries_poll_dma_threshold > 0 &&
		    job->byte_size <= (u64)aries_poll_dma_threshold);

	dma_sync_sg_for_device(&adev->pdev->dev, map->sgt.sgl, (int)map->sgt.nents, dir);
	if (dir == DMA_FROM_DEVICE) {
		ret = dma_submit(adev, (dma_addr_t)job->phy_addr, map->descs_daddr,
				 (size_t)job->byte_size, dir, true, use_poll, poll_timeout_us);
	} else {
		ret = dma_submit(adev, map->descs_daddr, (dma_addr_t)job->phy_addr,
				 (size_t)job->byte_size, dir, true, use_poll, poll_timeout_us);
	}
	dma_sync_sg_for_cpu(&adev->pdev->dev, map->sgt.sgl, (int)map->sgt.nents, dir);

	if (used_tmp)
		unmap_user_sg(adev->pdev, dir, &tmp_map);

out_put:
	atomic_set(&ctx->busy, 0);
	kref_put(&ctx->refcount, dma_ctx_release);
	return ret < 0 ? (int)ret : 0;
}

ssize_t aries_dma_direct_rw(struct aries_open_dev *adev, char __user *buf, size_t count,
			    loff_t off, enum dma_data_direction dir)
{
	struct aries_sg_mapping map;
	bool use_poll;
	ssize_t ret;

	if ((off >= (loff_t)ARIES_L2SRAM0_START && off < (loff_t)ARIES_L2SRAM0_END) ||
	    (off >= (loff_t)ARIES_L2SRAM1_START && off < (loff_t)ARIES_L2SRAM1_END))
		return -EINVAL;

	ret = map_user_sg(adev, (u64)(uintptr_t)buf, count, dir,
			  dir == DMA_FROM_DEVICE ? FOLL_WRITE : 0, &map);
	if (ret < 0)
		return ret;

	use_poll = (aries_poll_dma_threshold > 0 && count <= aries_poll_dma_threshold);

	dma_sync_sg_for_device(&adev->pdev->dev, map.sgt.sgl, (int)map.sgt.nents, dir);
	if (dir == DMA_FROM_DEVICE)
		ret = dma_submit(adev, (dma_addr_t)off, map.descs_daddr, count, dir, true,
				 use_poll, ARIES_DMA_DEFAULT_POLL_US);
	else
		ret = dma_submit(adev, map.descs_daddr, (dma_addr_t)off, count, dir, true,
				 use_poll, ARIES_DMA_DEFAULT_POLL_US);
	dma_sync_sg_for_cpu(&adev->pdev->dev, map.sgt.sgl, (int)map.sgt.nents, dir);

	unmap_user_sg(adev->pdev, dir, &map);
	return ret;
}
