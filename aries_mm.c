/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - On-Card NPU DDR Allocator
 *
 * Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-20.
 *
 * Dual red-black tree free-list allocator (by address for O(log N) coalescing
 * and fixed-address requests; by size for best-fit allocation) with per-FD
 * rhashtable ownership tracking so process crashes release every byte cleanly.
 */

#include <linux/errno.h>
#include <linux/math.h>
#include <linux/slab.h>

#include "aries_open.h"

const struct rhashtable_params aries_ddr_rht_params = {
	.key_len = sizeof(u64),
	.key_offset = offsetof(struct aries_ddr_alloc_blk, addr),
	.head_offset = offsetof(struct aries_ddr_alloc_blk, node),
};

static inline u64 align_up_u64(u64 val, u64 align)
{
	return (val + (align - 1)) & ~(align - 1);
}

static int mm_tree_insert(struct aries_mm_tree *tree, struct aries_mm_node *node)
{
	struct rb_node **link = &tree->root.rb_node;
	struct rb_node *parent = NULL;

	RB_CLEAR_NODE(&node->rb);
	INIT_LIST_HEAD(&node->dup_list);

	while (*link) {
		struct aries_mm_node *cur = rb_entry(*link, struct aries_mm_node, rb);

		parent = *link;
		if (node->key < cur->key) {
			link = &(*link)->rb_left;
		} else if (node->key > cur->key) {
			link = &(*link)->rb_right;
		} else if (tree->allow_dups) {
			list_add_tail(&node->dup_list, &cur->dup_list);
			return 0;
		} else {
			WARN_ON_ONCE(1);
			return -EEXIST;
		}
	}

	rb_link_node(&node->rb, parent, link);
	rb_insert_color(&node->rb, &tree->root);
	return 0;
}

static void mm_tree_delete(struct aries_mm_tree *tree, struct aries_mm_node *node)
{
	if (RB_EMPTY_NODE(&node->rb)) {
		list_del_init(&node->dup_list);
		return;
	}

	if (list_empty(&node->dup_list)) {
		rb_erase(&node->rb, &tree->root);
	} else {
		struct aries_mm_node *rep = list_first_entry(&node->dup_list,
							     struct aries_mm_node, dup_list);
		list_del_init(&node->dup_list);
		rb_replace_node(&node->rb, &rep->rb, &tree->root);
	}
	RB_CLEAR_NODE(&node->rb);
}

static struct aries_mm_node *mm_tree_lower_bound(struct aries_mm_tree *tree, u64 key)
{
	struct rb_node *rb = tree->root.rb_node;
	struct aries_mm_node *best = NULL;

	while (rb) {
		struct aries_mm_node *node = rb_entry(rb, struct aries_mm_node, rb);

		if (key > node->key) {
			rb = rb->rb_right;
		} else {
			best = node;
			rb = rb->rb_left;
		}
	}
	return best;
}

static struct aries_mm_node *mm_tree_find_le(struct aries_mm_tree *tree, u64 key)
{
	struct rb_node *rb = tree->root.rb_node;
	struct aries_mm_node *best = NULL;

	while (rb) {
		struct aries_mm_node *node = rb_entry(rb, struct aries_mm_node, rb);

		if (key < node->key) {
			rb = rb->rb_left;
		} else {
			best = node;
			rb = rb->rb_right;
		}
	}
	return best;
}

static struct aries_mm_node *mm_tree_next(struct aries_mm_node *node)
{
	struct aries_mm_node *next = list_next_entry(node, dup_list);

	if (!RB_EMPTY_NODE(&next->rb))
		return rb_entry_safe(rb_next(&next->rb), struct aries_mm_node, rb);
	return next;
}

static struct aries_mm_node *mm_tree_prev(struct aries_mm_node *node)
{
	if (!RB_EMPTY_NODE(&node->rb))
		return rb_entry_safe(rb_prev(&node->rb), struct aries_mm_node, rb);
	return list_prev_entry(node, dup_list);
}

static inline struct aries_ddr_free_blk *blk_from_size(struct aries_mm_node *n)
{
	return n ? container_of(n, struct aries_ddr_free_blk, by_size) : NULL;
}

static inline struct aries_ddr_free_blk *blk_from_addr(struct aries_mm_node *n)
{
	return n ? container_of(n, struct aries_ddr_free_blk, by_addr) : NULL;
}

int aries_mm_init(struct aries_open_dev *adev)
{
	int banks, i;

	mutex_init(&adev->ddr.lock);
	INIT_LIST_HEAD(&adev->ddr.graveyard);
	atomic64_set(&adev->ddr.next_id, 0);
	banks = (1 << (adev->info.card.dram_type + 1)) / 4;
	if (banks <= 0)
		banks = 1;
	if (banks > ARIES_MAX_DDR_BANKS)
		banks = ARIES_MAX_DDR_BANKS;
	adev->ddr.num_banks = banks;

	for (i = 0; i < banks; i++) {
		struct aries_ddr_bank *bank = &adev->ddr.banks[i];
		struct aries_ddr_free_blk *fblk;

		bank->base = ARIES_DRAM_BASE_ADDR + ARIES_DRAM_BANK_SIZE * (u64)i;
		bank->total = ARIES_DRAM_BANK_SIZE;
		bank->avail = ARIES_DRAM_BANK_SIZE;
		bank->addr_tree.root = RB_ROOT;
		bank->addr_tree.allow_dups = false;
		bank->size_tree.root = RB_ROOT;
		bank->size_tree.allow_dups = true;

		fblk = kmalloc(sizeof(*fblk), GFP_KERNEL);
		if (!fblk) {
			adev->ddr.num_banks = i;
			aries_mm_destroy(adev);
			return -ENOMEM;
		}
		fblk->by_addr.key = bank->base;
		fblk->by_size.key = bank->total;
		mm_tree_insert(&bank->addr_tree, &fblk->by_addr);
		mm_tree_insert(&bank->size_tree, &fblk->by_size);
	}

	return 0;
}

void aries_mm_destroy(struct aries_open_dev *adev)
{
	struct aries_ddr_alloc_blk *ablk, *tmp;
	int i;

	if (adev->ddr.num_banks == 0)
		return;

	mutex_lock(&adev->ddr.lock);
	/* The free trees are about to go away. Discard only the held metadata. */
	list_for_each_entry_safe(ablk, tmp, &adev->ddr.graveyard, graveyard_node) {
		list_del(&ablk->graveyard_node);
		kfree(ablk->spare_fblk);
		kfree(ablk);
	}
	for (i = 0; i < adev->ddr.num_banks; i++) {
		struct aries_ddr_bank *bank = &adev->ddr.banks[i];
		struct rb_node *rb = rb_first(&bank->addr_tree.root);

		while (rb) {
			struct aries_mm_node *node = rb_entry(rb, struct aries_mm_node, rb);
			struct aries_mm_node *next = mm_tree_next(node);
			struct aries_ddr_free_blk *fblk = blk_from_addr(node);

			mm_tree_delete(&bank->addr_tree, &fblk->by_addr);
			mm_tree_delete(&bank->size_tree, &fblk->by_size);
			kfree(fblk);
			rb = next ? &next->rb : NULL;
		}
	}
	adev->ddr.num_banks = 0;
	mutex_unlock(&adev->ddr.lock);
	mutex_destroy(&adev->ddr.lock);
}

static struct aries_ddr_free_blk *take_spare_fblk(struct aries_ddr_alloc_blk *ablk)
{
	struct aries_ddr_free_blk *fblk = ablk->spare_fblk;

	if (fblk) {
		ablk->spare_fblk = NULL;
		return fblk;
	}
	return kmalloc(sizeof(*fblk), GFP_KERNEL);
}

static void ddr_release_block_locked(struct aries_open_dev *adev,
				     struct aries_open_file *afp,
				     struct aries_ddr_alloc_blk *ablk)
{
	struct aries_ddr_bank *bank = ablk->bank;
	struct aries_ddr_free_blk *next_blk, *prev_blk, *cur_blk;

	if (RB_EMPTY_ROOT(&bank->addr_tree.root)) {
		cur_blk = take_spare_fblk(ablk);
		if (!cur_blk) {
			dev_err(&adev->pdev->dev, "ddr free: OOM coalescing empty tree\n");
			return;
		}
		cur_blk->by_addr.key = ablk->addr;
		cur_blk->by_size.key = ablk->size;
		if (mm_tree_insert(&bank->addr_tree, &cur_blk->by_addr) == 0)
			mm_tree_insert(&bank->size_tree, &cur_blk->by_size);
		else
			kfree(cur_blk);
	} else {
		next_blk = blk_from_addr(mm_tree_lower_bound(&bank->addr_tree, ablk->addr));
		if (next_blk) {
			if (ablk->addr + ablk->size == next_blk->by_addr.key) {
				mm_tree_delete(&bank->size_tree, &next_blk->by_size);
				next_blk->by_addr.key = ablk->addr;
				next_blk->by_size.key += ablk->size;
				cur_blk = next_blk;
			} else {
				cur_blk = take_spare_fblk(ablk);
				if (!cur_blk) {
					dev_err(&adev->pdev->dev, "ddr free: OOM inserting block\n");
					return;
				}
				cur_blk->by_addr.key = ablk->addr;
				cur_blk->by_size.key = ablk->size;
				if (mm_tree_insert(&bank->addr_tree, &cur_blk->by_addr) < 0) {
					kfree(cur_blk);
					return;
				}
			}

			prev_blk = blk_from_addr(mm_tree_prev(&cur_blk->by_addr));
			if (prev_blk &&
			    prev_blk->by_addr.key + prev_blk->by_size.key == cur_blk->by_addr.key) {
				mm_tree_delete(&bank->addr_tree, &prev_blk->by_addr);
				mm_tree_delete(&bank->size_tree, &prev_blk->by_size);
				cur_blk->by_addr.key = prev_blk->by_addr.key;
				cur_blk->by_size.key += prev_blk->by_size.key;
				kfree(prev_blk);
			}
			mm_tree_insert(&bank->size_tree, &cur_blk->by_size);
		} else {
			struct rb_node *last = rb_last(&bank->addr_tree.root);

			prev_blk = blk_from_addr(rb_entry(last, struct aries_mm_node, rb));
			if (prev_blk->by_addr.key + prev_blk->by_size.key == ablk->addr) {
				mm_tree_delete(&bank->size_tree, &prev_blk->by_size);
				prev_blk->by_size.key += ablk->size;
				mm_tree_insert(&bank->size_tree, &prev_blk->by_size);
			} else {
				cur_blk = take_spare_fblk(ablk);
				if (!cur_blk) {
					dev_err(&adev->pdev->dev, "ddr free: OOM appending block\n");
					return;
				}
				cur_blk->by_addr.key = ablk->addr;
				cur_blk->by_size.key = ablk->size;
				if (mm_tree_insert(&bank->addr_tree, &cur_blk->by_addr) == 0)
					mm_tree_insert(&bank->size_tree, &cur_blk->by_size);
				else
					kfree(cur_blk);
			}
		}
	}

	bank->avail += ablk->size;
	if (afp->proc)
		atomic64_sub((s64)ablk->size, &afp->proc->mem_used);
}

int aries_mm_alloc(struct aries_open_dev *adev, struct aries_open_file *afp, aries_memory *req)
{
	u64 size = req->byte_size;
	u64 align = req->byte_alignment ? (1ULL << req->byte_alignment) : 0;
	int idx, ret;

	if (size == 0)
		return -EINVAL;

	ret = mutex_lock_interruptible(&adev->ddr.lock);
	if (ret < 0)
		return ret;
	if (unlikely(aries_dma_must_hold(adev))) {
		ret = -EIO;
		goto out_unlock;
	}

	for (idx = 0; idx < adev->ddr.num_banks; idx++) {
		struct aries_ddr_bank *bank = &adev->ddr.banks[idx];
		struct aries_ddr_free_blk *fblk;

		if (size > bank->avail)
			continue;
		if (align > 0 && bank->base + bank->total <= align_up_u64(bank->base, align))
			continue;
		if (req->phy_addr > 0 &&
		    (req->phy_addr < bank->base || req->phy_addr >= bank->base + bank->total))
			continue;

		if (req->phy_addr > 0)
			fblk = blk_from_addr(mm_tree_find_le(&bank->addr_tree, req->phy_addr));
		else
			fblk = blk_from_size(mm_tree_lower_bound(&bank->size_tree, size));

		while (fblk) {
			struct aries_ddr_alloc_blk *ablk;
			u64 blk_start = fblk->by_addr.key;
			u64 blk_end = blk_start + fblk->by_size.key;
			u64 addr;

			if (req->phy_addr > 0) {
				if (req->phy_addr < blk_start || req->phy_addr > blk_end ||
				    req->phy_addr + size > blk_end ||
				    req->phy_addr + size < req->phy_addr) {
					ret = -ENOMEM;
					goto out_unlock;
				}
				addr = req->phy_addr;
			} else if (align > 0) {
				addr = align_up_u64(blk_start, align);
			} else {
				addr = blk_start;
			}

			if (addr + size > blk_end || addr + size < addr) {
				fblk = blk_from_size(mm_tree_next(&fblk->by_size));
				continue;
			}

			ablk = kmalloc(sizeof(*ablk), GFP_KERNEL);
			if (!ablk) {
				ret = -ENOMEM;
				goto out_unlock;
			}
			ablk->spare_fblk = kmalloc(sizeof(*ablk->spare_fblk), GFP_KERNEL);
			if (!ablk->spare_fblk) {
				kfree(ablk);
				ret = -ENOMEM;
				goto out_unlock;
			}
			ablk->id = (u64)atomic64_inc_return(&adev->ddr.next_id);

			if (addr > blk_start && addr + size < blk_end) {
				struct aries_ddr_free_blk *tail_blk = kmalloc(sizeof(*tail_blk),
									      GFP_KERNEL);
				if (!tail_blk) {
					kfree(ablk->spare_fblk);
					kfree(ablk);
					ret = -ENOMEM;
					goto out_unlock;
				}

				ablk->addr = addr;
				ablk->size = size;
				ablk->bank = bank;
				ret = rhashtable_insert_fast(&afp->ddr_allocs, &ablk->node,
							     aries_ddr_rht_params);
				if (ret) {
					kfree(tail_blk);
					kfree(ablk->spare_fblk);
					kfree(ablk);
					goto out_unlock;
				}

				mm_tree_delete(&bank->size_tree, &fblk->by_size);
				tail_blk->by_addr.key = addr + size;
				tail_blk->by_size.key = blk_end - (addr + size);
				fblk->by_size.key = addr - blk_start;
				mm_tree_insert(&bank->addr_tree, &tail_blk->by_addr);
				mm_tree_insert(&bank->size_tree, &tail_blk->by_size);
				mm_tree_insert(&bank->size_tree, &fblk->by_size);
			} else {
				ablk->addr = addr;
				ablk->size = size;
				ablk->bank = bank;
				ret = rhashtable_insert_fast(&afp->ddr_allocs, &ablk->node,
							     aries_ddr_rht_params);
				if (ret) {
					kfree(ablk->spare_fblk);
					kfree(ablk);
					goto out_unlock;
				}

				mm_tree_delete(&bank->size_tree, &fblk->by_size);
				if (size == fblk->by_size.key) {
					mm_tree_delete(&bank->addr_tree, &fblk->by_addr);
					kfree(fblk);
				} else if (blk_start == addr) {
					fblk->by_addr.key += size;
					fblk->by_size.key -= size;
					mm_tree_insert(&bank->size_tree, &fblk->by_size);
				} else {
					fblk->by_size.key -= size;
					mm_tree_insert(&bank->size_tree, &fblk->by_size);
				}
			}

			bank->avail -= size;
			if (afp->proc)
				atomic64_add((s64)size, &afp->proc->mem_used);

			/* Opaque non-zero ID instead of raw kernel heap pointer */
			req->handle = (void *)(uintptr_t)ablk->id;
			req->phy_addr = ablk->addr;
			ret = 0;
			goto out_unlock;
		}
	}

	ret = -ENOMEM;

out_unlock:
	mutex_unlock(&adev->ddr.lock);
	return ret;
}

int aries_mm_free(struct aries_open_dev *adev, struct aries_open_file *afp, u64 addr)
{
	struct aries_ddr_alloc_blk *ablk;
	int ret;

	ret = mutex_lock_interruptible(&adev->ddr.lock);
	if (ret < 0)
		return ret;

	ablk = rhashtable_lookup_fast(&afp->ddr_allocs, &addr, aries_ddr_rht_params);
	if (!ablk) {
		mutex_unlock(&adev->ddr.lock);
		return -ENOENT;
	}
	/* Keep ownership until fd release, including allocation rollback. */
	if (unlikely(aries_dma_must_hold(adev))) {
		mutex_unlock(&adev->ddr.lock);
		return -EIO;
	}

	rhashtable_remove_fast(&afp->ddr_allocs, &ablk->node, aries_ddr_rht_params);
	ddr_release_block_locked(adev, afp, ablk);
	kfree(ablk->spare_fblk);
	kfree(ablk);

	mutex_unlock(&adev->ddr.lock);
	return 0;
}

static void ddr_free_cb(void *ptr, void *arg)
{
	struct aries_ddr_alloc_blk *ablk = ptr;
	struct aries_open_file *afp = arg;

	if (unlikely(aries_dma_must_hold(afp->adev))) {
		if (afp->proc)
			atomic64_sub((s64)ablk->size, &afp->proc->mem_used);
		list_add_tail(&ablk->graveyard_node, &afp->adev->ddr.graveyard);
		return;
	}
	ddr_release_block_locked(afp->adev, afp, ablk);
	kfree(ablk->spare_fblk);
	kfree(ablk);
}

void aries_mm_free_all(struct aries_open_dev *adev, struct aries_open_file *afp)
{
	if (!afp->ddr_ht_init)
		return;
	mutex_lock(&adev->ddr.lock);
	rhashtable_free_and_destroy(&afp->ddr_allocs, ddr_free_cb, afp);
	afp->ddr_ht_init = false;
	mutex_unlock(&adev->ddr.lock);
}

void aries_mm_stats(struct aries_open_dev *adev, u64 *total_bytes, u64 *free_bytes)
{
	u64 total = 0, avail = 0;
	int i;

	mutex_lock(&adev->ddr.lock);
	for (i = 0; i < adev->ddr.num_banks; i++) {
		total += adev->ddr.banks[i].total;
		avail += adev->ddr.banks[i].avail;
	}
	mutex_unlock(&adev->ddr.lock);

	if (total_bytes)
		*total_bytes = total;
	if (free_bytes)
		*free_bytes = avail;
}
