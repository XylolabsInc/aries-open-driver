/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Mobilint ARIES Open Linux PCIe Driver - Core Scheduler, CQ, & Snapshots
 *
 * Copyright (c) 2026 Jiyong Youn (hletrd), Xylolabs Inc.
 * Portions derived from Mobilint aries-driver 1.15 (public package mobilint-aries-driver),
 * Copyright (c) 2019- Mobilint Inc., GPL kernel module. Modified by Jiyong Youn (hletrd), Xylolabs Inc., last on 2026-12-16.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>

#include "aries_compat.h"
#include "aries_open.h"

static inline int ts_next_idx(int idx)
{
	idx++;
	return idx >= TOTAL_TIME_QUEUE_ENTRIES ? 0 : idx;
}

static inline int ts_prev_idx(int idx)
{
	idx--;
	return idx < 0 ? (TOTAL_TIME_QUEUE_ENTRIES - 1) : idx;
}

int aries_core_init(struct aries_open_dev *adev)
{
	int i;

	mutex_init(&adev->cores.lock);
	init_waitqueue_head(&adev->cores.waitq);
	atomic64_set(&adev->cores.avail_seq, 0);
	adev->cores.global_lock_count = 0;

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		init_waitqueue_head(&adev->cores.slots[i].waitq);
		INIT_LIST_HEAD(&adev->cores.slots[i].waiters);
		adev->cores.slots[i].state = ARIES_CORE_IDLE;
		adev->cores.slots[i].nr_infers = 0;
		adev->cores.slots[i].owner = NULL;
		adev->cores.slots[i].lock_count = 0;
	}

	mutex_init(&adev->ts_lock);
	adev->ts_ring = kcalloc(TOTAL_TIME_QUEUE_ENTRIES * ARIES_NUM_ALL_CORES,
				sizeof(*adev->ts_ring), GFP_KERNEL);
	if (!adev->ts_ring)
		return -ENOMEM;

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++)
		adev->ts_head[i] = 0;

	return 0;
}

void aries_core_destroy(struct aries_open_dev *adev)
{
	mutex_lock(&adev->ts_lock);
	kfree(adev->ts_ring);
	adev->ts_ring = NULL;
	mutex_unlock(&adev->ts_lock);
	mutex_destroy(&adev->ts_lock);
	mutex_destroy(&adev->cores.lock);
}

static void record_begin_ts(struct aries_open_dev *adev, int seq)
{
	s64 now = ktime_to_us(ktime_get());
	int head, j;

	mutex_lock(&adev->ts_lock);
	if (!adev->ts_ring) {
		mutex_unlock(&adev->ts_lock);
		return;
	}
	head = adev->ts_head[seq];
	adev->ts_ring[seq * TOTAL_TIME_QUEUE_ENTRIES + head].begin_time_us = now;
	adev->ts_ring[seq * TOTAL_TIME_QUEUE_ENTRIES + head].pid = current->tgid;

	if (seq % ARIES_NUM_CORES == 0) {
		for (j = 1; j < ARIES_NUM_CORES; j++) {
			int loc = seq + j;
			int lh = adev->ts_head[loc];

			adev->ts_ring[loc * TOTAL_TIME_QUEUE_ENTRIES + lh].begin_time_us = now;
			adev->ts_ring[loc * TOTAL_TIME_QUEUE_ENTRIES + lh].pid = current->tgid;
		}
	}
	mutex_unlock(&adev->ts_lock);
}

static void record_end_ts_locked(struct aries_open_dev *adev, int seq, s64 now)
{
	int head = adev->ts_head[seq];
	int j;

	if (!adev->ts_ring)
		return;

	adev->ts_ring[seq * TOTAL_TIME_QUEUE_ENTRIES + head].end_time_us = now;
	adev->ts_head[seq] = ts_next_idx(head);

	if (seq % ARIES_NUM_CORES == 0) {
		for (j = 1; j < ARIES_NUM_CORES; j++) {
			int loc = seq + j;
			int lh = adev->ts_head[loc];

			adev->ts_ring[loc * TOTAL_TIME_QUEUE_ENTRIES + lh].end_time_us = now;
			adev->ts_head[loc] = ts_next_idx(lh);
		}
	}
}

void aries_core_wake_all(struct aries_open_dev *adev)
{
	int i;

	wake_up_interruptible_all(&adev->cores.waitq);
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++)
		wake_up_interruptible_all(&adev->cores.slots[i].waitq);
}

void aries_core_irq_notify(struct aries_open_dev *adev)
{
	u32 toggle, diff;
	s64 now;
	bool any_done = false;
	int i;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
		return;

	mutex_lock(&adev->ts_lock);
	toggle = aries_npu_read32(adev, ARIES_REG_NPU_DONE_TOGGLE);
	if (toggle == 0xFFFFFFFFU) {
		mutex_unlock(&adev->ts_lock);
		return;
	}

	diff = toggle ^ adev->npu_done_prev;
	adev->npu_done_prev = toggle;
	if (!diff) {
		mutex_unlock(&adev->ts_lock);
		return;
	}

	now = ktime_to_us(ktime_get());
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if ((diff & BIT(i)) && !aries_core_is_done(adev, i)) {
			WRITE_ONCE(adev->cores.slots[i].state, ARIES_CORE_DONE);
			wake_up_interruptible(&adev->cores.slots[i].waitq);
			record_end_ts_locked(adev, i, now);
			any_done = true;
		}
	}
	mutex_unlock(&adev->ts_lock);

	if (any_done) {
		atomic64_inc(&adev->cores.avail_seq);
		wake_up_interruptible_all(&adev->cores.waitq);
	}
}

static bool validate_lock_request(const struct aries_core_selection *sel, u32 mode)
{
	bool c0_g = sel->cores[0];
	bool c1_g = sel->cores[5];
	bool c0_any = sel->cores[1] || sel->cores[2] || sel->cores[3] || sel->cores[4];
	bool c0_all = sel->cores[1] && sel->cores[2] && sel->cores[3] && sel->cores[4];
	bool c1_any = sel->cores[6] || sel->cores[7] || sel->cores[8] || sel->cores[9];
	bool c1_all = sel->cores[6] && sel->cores[7] && sel->cores[8] && sel->cores[9];

	switch (mode) {
	case ARIES_LOCK_CORE_SINGLE:
		return (c0_any || c1_any) && !c0_g && !c1_g;
	case ARIES_LOCK_CORE_CLUSTER:
		if (!c0_g && !c1_g)
			return false;
		if (c0_g ? !c0_all : c0_any)
			return false;
		if (c1_g ? !c1_all : c1_any)
			return false;
		return true;
	case ARIES_LOCK_CORE_ALL:
		return c0_g && c0_all && c1_g && c1_all;
	default:
		return false;
	}
}

static bool cluster_is_free(struct aries_open_dev *adev, int base)
{
	int i;

	for (i = 0; i < ARIES_NUM_CORES; i++) {
		int seq = base + i;

		if (adev->cores.slots[seq].owner || !aries_core_is_done(adev, seq))
			return false;
	}
	return true;
}

static bool try_pick_cores(struct aries_open_dev *adev, const struct aries_core_selection *avail,
			   u32 mode, struct aries_core_selection *picked)
{
	int i;

	memset(picked, 0, sizeof(*picked));

	switch (mode) {
	case ARIES_LOCK_CORE_SINGLE:
		for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
			if (!avail->cores[i])
				continue;
			if (adev->cores.slots[i].owner || !aries_core_is_done(adev, i))
				continue;
			picked->cores[i] = true;
			return true;
		}
		return false;
	case ARIES_LOCK_CORE_CLUSTER:
		if (avail->cores[0] && cluster_is_free(adev, 0)) {
			for (i = 0; i < ARIES_NUM_CORES; i++)
				picked->cores[i] = true;
			return true;
		}
		if (avail->cores[5] && cluster_is_free(adev, 5)) {
			for (i = 5; i < ARIES_NUM_ALL_CORES; i++)
				picked->cores[i] = true;
			return true;
		}
		return false;
	case ARIES_LOCK_CORE_ALL:
		if (cluster_is_free(adev, 0) && cluster_is_free(adev, 5)) {
			for (i = 0; i < ARIES_NUM_ALL_CORES; i++)
				picked->cores[i] = true;
			return true;
		}
		return false;
	default:
		return false;
	}
}

long aries_core_lock(struct aries_open_dev *adev,
		     struct aries_core_selection_with_mode *req,
		     struct aries_open_file *afp)
{
	struct aries_core_selection picked = { { 0 } };
	struct list_head waiters[ARIES_NUM_ALL_CORES];
	bool enqueued = false;
	long ret;
	int i;

	if (!validate_lock_request(&req->selection, req->mode))
		return -EINVAL;

	ret = mutex_lock_interruptible(&adev->cores.lock);
	if (ret < 0)
		return ret;

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (req->selection.cores[i]) {
			INIT_LIST_HEAD(&waiters[i]);
			list_add_tail(&waiters[i], &adev->cores.slots[i].waiters);
		}
	}
	enqueued = true;
	mutex_unlock(&adev->cores.lock);

	for (;;) {
		struct aries_core_selection heads = { { 0 } };
		bool any_head = false;
		s64 seq;

		ret = mutex_lock_interruptible(&adev->cores.lock);
		if (ret < 0)
			goto err_dequeue;

		seq = atomic64_read(&adev->cores.avail_seq);
		for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
			if (req->selection.cores[i] &&
			    adev->cores.slots[i].waiters.next == &waiters[i]) {
				heads.cores[i] = true;
				any_head = true;
			}
		}

		if (any_head && try_pick_cores(adev, &heads, req->mode, &picked)) {
			req->current_lock_count = ++adev->cores.global_lock_count;
			req->last_lock_count = 0;

			for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
				if (picked.cores[i]) {
					adev->cores.slots[i].owner = afp;
					if (adev->cores.slots[i].lock_count > req->last_lock_count)
						req->last_lock_count =
							adev->cores.slots[i].lock_count;
					adev->cores.slots[i].lock_count =
						adev->cores.global_lock_count;
				}
				if (req->selection.cores[i])
					list_del(&waiters[i]);
			}
			enqueued = false;
			atomic64_inc(&adev->cores.avail_seq);
			mutex_unlock(&adev->cores.lock);
			wake_up_interruptible_all(&adev->cores.waitq);

			req->selection = picked;
			return 0;
		}
		mutex_unlock(&adev->cores.lock);

		if (wait_event_interruptible(adev->cores.waitq,
					     atomic64_read(&adev->cores.avail_seq) != seq ||
					     atomic_read(&adev->removing))) {
			ret = -ERESTARTSYS;
			goto err_dequeue;
		}
		if (atomic_read(&adev->removing)) {
			ret = -ENODEV;
			goto err_dequeue;
		}
	}

err_dequeue:
	mutex_lock(&adev->cores.lock);
	if (enqueued) {
		for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
			if (req->selection.cores[i])
				list_del(&waiters[i]);
		}
	}
	atomic64_inc(&adev->cores.avail_seq);
	mutex_unlock(&adev->cores.lock);
	wake_up_interruptible_all(&adev->cores.waitq);
	return ret;
}

static void core_soft_reset_pulse(struct aries_open_dev *adev, int cl, int hc)
{
	aries_core_write_control(adev, cl, hc, 0x08);
	(void)aries_core_read_control(adev, cl, hc);
	udelay(1);
	aries_core_write_control(adev, cl, hc, 0x00);
	(void)aries_core_read_control(adev, cl, hc);
}

static void sync_core_done_toggle_bit(struct aries_open_dev *adev, int seq)
{
	u32 cur_toggle;

	mutex_lock(&adev->ts_lock);
	cur_toggle = aries_npu_read32(adev, ARIES_REG_NPU_DONE_TOGGLE);
	if (cur_toggle != 0xFFFFFFFFU)
		adev->npu_done_prev = (adev->npu_done_prev & ~BIT(seq)) |
				      (cur_toggle & BIT(seq));
	mutex_unlock(&adev->ts_lock);
}

static bool sample_cores_idle(struct aries_open_dev *adev,
			      const struct aries_core_selection *sel,
			      bool idle_out[ARIES_NUM_ALL_CORES])
{
	u16 run_pre[ARIES_NUM_ALL_CORES * ARIES_NUM_DBG_DEP_REGS];
	u16 done_pre[ARIES_NUM_ALL_CORES * ARIES_NUM_DBG_DEP_REGS];
	u16 run_post[ARIES_NUM_ALL_CORES * ARIES_NUM_DBG_DEP_REGS];
	u16 done_post[ARIES_NUM_ALL_CORES * ARIES_NUM_DBG_DEP_REGS];
	bool all_idle = true;
	int i, j;

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		int cl, hc;

		idle_out[i] = true;
		if (!sel->cores[i] || aries_core_is_done(adev, i))
			continue;
		cl = aries_seq_cluster(i);
		hc = aries_seq_hw_core(i);
		aries_core_write_dbg_cfg(adev, cl, hc, 0x0);
		for (j = 0; j < ARIES_NUM_DBG_DEP_REGS; j++)
			run_pre[i * ARIES_NUM_DBG_DEP_REGS + j] =
				(u16)(aries_core_read_dbg_dep(adev, j, cl, hc) & 0xFFFFU);
		aries_core_write_dbg_cfg(adev, cl, hc, 0x2);
		for (j = 0; j < ARIES_NUM_DBG_DEP_REGS; j++)
			done_pre[i * ARIES_NUM_DBG_DEP_REGS + j] =
				(u16)(aries_core_read_dbg_dep(adev, j, cl, hc) & 0xFFFFU);
	}

	msleep(20);

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		int cl, hc;

		if (!sel->cores[i] || aries_core_is_done(adev, i))
			continue;
		cl = aries_seq_cluster(i);
		hc = aries_seq_hw_core(i);
		aries_core_write_dbg_cfg(adev, cl, hc, 0x0);
		for (j = 0; j < ARIES_NUM_DBG_DEP_REGS; j++)
			run_post[i * ARIES_NUM_DBG_DEP_REGS + j] =
				(u16)(aries_core_read_dbg_dep(adev, j, cl, hc) & 0xFFFFU);
		aries_core_write_dbg_cfg(adev, cl, hc, 0x2);
		for (j = 0; j < ARIES_NUM_DBG_DEP_REGS; j++)
			done_post[i * ARIES_NUM_DBG_DEP_REGS + j] =
				(u16)(aries_core_read_dbg_dep(adev, j, cl, hc) & 0xFFFFU);

		for (j = 0; j < ARIES_NUM_DBG_DEP_REGS; j++) {
			int idx = i * ARIES_NUM_DBG_DEP_REGS + j;

			if (run_pre[idx] != run_post[idx] || done_pre[idx] != done_post[idx]) {
				idle_out[i] = false;
				all_idle = false;
				break;
			}
		}
	}
	return all_idle;
}

static void stop_and_quiesce_cores(struct aries_open_dev *adev,
				   const struct aries_core_selection *sel)
{
	bool idle[ARIES_NUM_ALL_CORES];
	int attempt, i, j;

	if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev)) {
		for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
			if (sel->cores[i]) {
				WRITE_ONCE(adev->cores.slots[i].state, ARIES_CORE_IDLE);
				wake_up_interruptible(&adev->cores.slots[i].waitq);
			}
		}
		return;
	}

	/* Issue stop command and sample debug dependency counters (retry once if busy) */
	for (attempt = 0; attempt < 2; attempt++) {
		for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
			int cl, hc;

			if (!sel->cores[i] || aries_core_is_done(adev, i))
				continue;

			cl = aries_seq_cluster(i);
			hc = aries_seq_hw_core(i);
			aries_core_write_control(adev, cl, hc, 0x02);
			if (i == 0 || i == 5) {
				for (j = 0; j < ARIES_LOCAL_CORES_PER_CL; j++)
					aries_core_write_control(adev, cl, j, 0x02);
			}
		}
		msleep(20);
		if (sample_cores_idle(adev, sel, idle))
			break;
	}

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		int cl, hc;

		if (!sel->cores[i] || aries_core_is_done(adev, i))
			continue;

		cl = aries_seq_cluster(i);
		hc = aries_seq_hw_core(i);
		if (!idle[i]) {
			dev_warn_ratelimited(&adev->pdev->dev,
					     "core seq=%d (cl%d hc%d) still active after STOP; forcing soft-reset\n",
					     i, cl, hc);
		}

		if (i == 0 || i == 5) {
			u32 cl_irq = aries_cluster_read_irq(adev, cl);

			if (cl_irq != 0 && cl_irq != 0xFFFFFFFFU) {
				dev_info_ratelimited(&adev->pdev->dev,
						     "quiesce cl%d irq reg=0x%08x -> 0\n",
						     cl, cl_irq);
				aries_cluster_write_irq(adev, cl, 0x0);
			}
		}

		/* Release STOP (0x02) via core soft-reset pulse (0x08 -> readback -> 0x00) */
		core_soft_reset_pulse(adev, cl, hc);
		if (i == 0 || i == 5) {
			for (j = 0; j < ARIES_LOCAL_CORES_PER_CL; j++)
				core_soft_reset_pulse(adev, cl, j);
		}
		sync_core_done_toggle_bit(adev, i);
		WRITE_ONCE(adev->cores.slots[i].state, ARIES_CORE_IDLE);
		wake_up_interruptible(&adev->cores.slots[i].waitq);
	}

	atomic64_inc(&adev->cores.avail_seq);
	wake_up_interruptible_all(&adev->cores.waitq);
}

static void record_missing_end_ts(struct aries_open_dev *adev,
				  const struct aries_core_selection *sel)
{
	s64 now = ktime_to_us(ktime_get());
	int i;

	mutex_lock(&adev->ts_lock);
	if (!adev->ts_ring) {
		mutex_unlock(&adev->ts_lock);
		return;
	}
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		int cur, prev;
		s64 b_prev, b_cur, e_cur;

		if (!sel->cores[i] || !aries_core_is_done(adev, i))
			continue;

		cur = adev->ts_head[i];
		prev = ts_prev_idx(cur);
		b_prev = adev->ts_ring[i * TOTAL_TIME_QUEUE_ENTRIES + prev].begin_time_us;
		b_cur = adev->ts_ring[i * TOTAL_TIME_QUEUE_ENTRIES + cur].begin_time_us;
		e_cur = adev->ts_ring[i * TOTAL_TIME_QUEUE_ENTRIES + cur].end_time_us;
		if (b_prev < b_cur && b_cur > e_cur) {
			adev->ts_ring[i * TOTAL_TIME_QUEUE_ENTRIES + cur].end_time_us = now;
			adev->ts_head[i] = ts_next_idx(cur);
		}
	}
	mutex_unlock(&adev->ts_lock);
}

long aries_core_unlock(struct aries_open_dev *adev,
		       const struct aries_core_selection *sel,
		       struct aries_open_file *afp)
{
	bool need_stop = false;
	int i;

	mutex_lock(&adev->cores.lock);
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (!sel->cores[i])
			continue;
		if (adev->cores.slots[i].owner != afp) {
			mutex_unlock(&adev->cores.lock);
			return -EACCES;
		}
		if (!aries_core_is_done(adev, i))
			need_stop = true;
	}
	mutex_unlock(&adev->cores.lock);

	if (need_stop)
		stop_and_quiesce_cores(adev, sel);

	record_missing_end_ts(adev, sel);

	mutex_lock(&adev->cores.lock);
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (!sel->cores[i])
			continue;
		adev->cores.slots[i].owner = NULL;
		atomic64_inc(&adev->cores.avail_seq);
	}
	mutex_unlock(&adev->cores.lock);
	wake_up_interruptible_all(&adev->cores.waitq);
	return 0;
}

long aries_core_unlock_all(struct aries_open_dev *adev, struct aries_open_file *afp)
{
	struct aries_core_selection sel = { { 0 } };
	bool any = false;
	int i;

	mutex_lock(&adev->cores.lock);
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (adev->cores.slots[i].owner == afp) {
			sel.cores[i] = true;
			any = true;
		}
	}
	mutex_unlock(&adev->cores.lock);

	return any ? aries_core_unlock(adev, &sel, afp) : 0;
}

static long submit_cores_internal(struct aries_open_dev *adev,
				  const struct aries_core_selection *sel,
				  bool use_cq, u32 cq_val,
				  struct aries_open_file *afp)
{
	int i;

	if (!aries_open_pci_online(adev->pdev))
		return -ENODEV;

	mutex_lock(&adev->cores.lock);
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (!sel->cores[i])
			continue;
		if (adev->cores.slots[i].owner != afp) {
			mutex_unlock(&adev->cores.lock);
			return -EACCES;
		}
		if (READ_ONCE(adev->cores.slots[i].state) == ARIES_CORE_RUNNING) {
			mutex_unlock(&adev->cores.lock);
			return -EBUSY;
		}
	}

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		int cl, hc;

		if (!sel->cores[i])
			continue;

		cl = aries_seq_cluster(i);
		hc = aries_seq_hw_core(i);

		/* Sync only this core's toggle bit so a stale prior toggle cannot race */
		sync_core_done_toggle_bit(adev, i);
		WRITE_ONCE(adev->cores.slots[i].state, ARIES_CORE_RUNNING);
		adev->cores.slots[i].nr_infers++;
		record_begin_ts(adev, i);

		if (use_cq) {
			aries_core_write_control(adev, cl, hc, 0x80);
			(void)aries_core_read_control(adev, cl, hc);
			udelay(1);
			aries_core_write_cmd_in(adev, cl, hc, 0x88);
			aries_core_write_cmd_in(adev, cl, hc, 0xC1);
			aries_core_write_cmd_in(adev, cl, hc, cq_val);
			aries_core_write_cmd_in(adev, cl, hc, 0x00);
			(void)aries_core_read_control(adev, cl, hc);
		} else {
			aries_core_write_control(adev, cl, hc, 0x08);
			(void)aries_core_read_control(adev, cl, hc);
			udelay(1);
			aries_core_write_control(adev, cl, hc, 0x01);
			(void)aries_core_read_control(adev, cl, hc);
			udelay(1);
			aries_core_write_control(adev, cl, hc, 0x00);
			(void)aries_core_read_control(adev, cl, hc);
		}
	}
	mutex_unlock(&adev->cores.lock);

	if (afp->proc)
		atomic_inc(&afp->proc->infer_count);
	return 0;
}

long aries_core_post_infer(struct aries_open_dev *adev,
			   const struct aries_core_selection *sel,
			   struct aries_open_file *afp)
{
	return submit_cores_internal(adev, sel, false, 0, afp);
}

long aries_core_post_infer_cq(struct aries_open_dev *adev,
			      const struct aries_core_selection_with_value *req,
			      struct aries_open_file *afp)
{
	return submit_cores_internal(adev, &req->selection, true, req->value, afp);
}

static void log_wait_timeout_diag(struct aries_open_dev *adev, int seq)
{
	int cl = aries_seq_cluster(seq);
	int hc = aries_seq_hw_core(seq);
	u32 toggle, prev, istatus, imask, clk_top, clk_sub, cl0_irq, cl1_irq, core_st, core_ctl;

	mutex_lock(&adev->ts_lock);
	prev = adev->npu_done_prev;
	toggle = aries_npu_read32(adev, ARIES_REG_NPU_DONE_TOGGLE);
	mutex_unlock(&adev->ts_lock);

	istatus = aries_breg_read(adev, ARIES_BREG_ISTATUS_HOST);
	imask = aries_breg_read(adev, ARIES_BREG_IMASK_HOST);
	clk_top = aries_npu_read32(adev, ARIES_REG_CLK_GATE_TOP);
	clk_sub = aries_npu_read32(adev, ARIES_REG_CLK_GATE_SUB);
	cl0_irq = aries_cluster_read_irq(adev, 0);
	cl1_irq = aries_cluster_read_irq(adev, 1);
	core_st = aries_core_read_status(adev, cl, hc);
	core_ctl = aries_core_read_control(adev, cl, hc);

	dev_warn_ratelimited(&adev->pdev->dev,
			     "wait_done timeout seq=%d (cl%d hc%d): toggle=0x%08x prev=0x%08x istatus=0x%08x imask=0x%08x clk_top=0x%08x clk_sub=0x%08x cl_irq=[0x%08x,0x%08x] core_st=0x%08x core_ctl=0x%08x\n",
			     seq, cl, hc, toggle, prev, istatus, imask, clk_top, clk_sub,
			     cl0_irq, cl1_irq, core_st, core_ctl);
}

long aries_core_wait_done(struct aries_open_dev *adev,
			  const struct aries_core_selection_with_timeout *req,
			  struct aries_open_file *afp)
{
	ktime_t deadline;
	int i;

	if (req->timeout_ms < 0)
		return -EINVAL;

	mutex_lock(&adev->cores.lock);
	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (req->selection.cores[i] && adev->cores.slots[i].owner != afp) {
			mutex_unlock(&adev->cores.lock);
			return -EACCES;
		}
	}
	mutex_unlock(&adev->cores.lock);

	if (adev->signal_mode == ARIES_SIG_POLL)
		deadline = ktime_add_ms(ktime_get(),
					min_t(s64, (s64)req->timeout_ms,
					      ARIES_CORE_POLL_WAIT_MAX_MS));
	else
		deadline = ktime_add_ms(ktime_get(), (s64)req->timeout_ms);

	for (i = 0; i < ARIES_NUM_ALL_CORES; i++) {
		if (!req->selection.cores[i])
			continue;

		if (adev->signal_mode == ARIES_SIG_POLL) {
			while (!aries_core_is_done(adev, i)) {
				if (atomic_read(&adev->removing) ||
				    !aries_open_pci_online(adev->pdev))
					return -ENODEV;
				aries_core_irq_notify(adev);
				if (aries_core_is_done(adev, i))
					break;
				if (signal_pending(current))
					return -ERESTARTSYS;
				if (ktime_after(ktime_get(), deadline)) {
					log_wait_timeout_diag(adev, i);
					return -ETIMEDOUT;
				}
				usleep_range(50, 150);
			}
			continue;
		}

		if (!aries_core_is_done(adev, i)) {
			s64 rem_ms = ktime_ms_delta(deadline, ktime_get());
			unsigned long wait_jiffies;
			long rem;

			if (rem_ms <= 0)
				wait_jiffies = 1;
			else
				wait_jiffies = msecs_to_jiffies((u64)min_t(s64, rem_ms,
									   (s64)UINT_MAX));
			if (wait_jiffies == 0)
				wait_jiffies = 1;

			rem = wait_event_interruptible_timeout(
				adev->cores.slots[i].waitq,
				aries_core_is_done(adev, i) || atomic_read(&adev->removing) ||
				!aries_open_pci_online(adev->pdev),
				wait_jiffies);
			if (rem < 0)
				return rem;
			if (atomic_read(&adev->removing) || !aries_open_pci_online(adev->pdev))
				return -ENODEV;
			if (!aries_core_is_done(adev, i)) {
				log_wait_timeout_diag(adev, i);
				aries_core_irq_notify(adev);
				if (!aries_core_is_done(adev, i))
					return -ETIMEDOUT;
				dev_warn_ratelimited(&adev->pdev->dev,
						     "wait_done seq=%d recovered via toggle poll (missed IRQ)\n",
						     i);
			}
		}
	}

	return 0;
}

long aries_core_submit_batch(struct aries_open_dev *adev,
			     struct aries_open_cq_batch *batch,
			     struct aries_open_file *afp)
{
	u32 i;
	long ret = 0;

	if (batch->count == 0 || batch->count > ARIES_OPEN_MAX_BATCH_OPS)
		return -EINVAL;

	batch->submitted = 0;
	for (i = 0; i < batch->count; i++) {
		const struct aries_open_cq_op *op = &batch->ops[i];
		struct aries_core_selection sel = { { 0 } };
		int c;
		bool any = false;

		for (c = 0; c < ARIES_NUM_ALL_CORES; c++) {
			if (op->core_mask & BIT(c)) {
				sel.cores[c] = true;
				any = true;
			}
		}
		if (!any)
			return -EINVAL;

		ret = submit_cores_internal(adev, &sel,
					    (op->flags & ARIES_OPEN_OP_USE_CQ) != 0,
					    op->cq_value, afp);
		if (ret < 0)
			return ret;

		batch->submitted++;

		if (op->flags & ARIES_OPEN_OP_WAIT_DONE) {
			struct aries_core_selection_with_timeout wt = {
				.selection = sel,
				.timeout_ms = op->timeout_ms ? (long)op->timeout_ms : 5000L,
			};

			ret = aries_core_wait_done(adev, &wt, afp);
			if (ret < 0)
				return ret;
		}
	}

	return 0;
}

/* Process usage snapshots */
void aries_snapshot_capture(struct aries_open_dev *adev, struct aries_open_file *afp)
{
	struct rhashtable_iter iter;
	struct aries_proc_ctx *proc;
	int count, idx = 0;

	mutex_lock(&adev->dev_lock);
	count = adev->proc_count;
	if (afp->snapshot.captured && count > afp->snapshot.capacity) {
		kfree(afp->snapshot.entries);
		afp->snapshot.entries = NULL;
		afp->snapshot.captured = false;
		afp->snapshot.capacity = 0;
	}
	if (!afp->snapshot.captured && count > 0) {
		afp->snapshot.entries = kcalloc((size_t)count, sizeof(*afp->snapshot.entries),
						GFP_KERNEL);
		if (!afp->snapshot.entries) {
			mutex_unlock(&adev->dev_lock);
			return;
		}
		afp->snapshot.capacity = count;
	}

	afp->snapshot.cursor = 0;
	rhashtable_walk_enter(&adev->proc_table, &iter);
	rhashtable_walk_start(&iter);
	while ((proc = rhashtable_walk_next(&iter)) != NULL) {
		if (IS_ERR(proc))
			continue;
		if (idx < afp->snapshot.capacity) {
			s64 used = atomic64_read(&proc->mem_used);

			afp->snapshot.entries[idx].pid = proc->pid;
			afp->snapshot.entries[idx].mem_used = used > 0 ? (u64)used : 0ULL;
			afp->snapshot.entries[idx].count = atomic_read(&proc->infer_count);
			idx++;
		}
	}
	rhashtable_walk_stop(&iter);
	rhashtable_walk_exit(&iter);

	afp->snapshot.count = idx;
	afp->snapshot.captured = true;
	mutex_unlock(&adev->dev_lock);
}

void aries_snapshot_release(struct aries_open_dev *adev, struct aries_open_file *afp)
{
	mutex_lock(&adev->dev_lock);
	kfree(afp->snapshot.entries);
	afp->snapshot.entries = NULL;
	afp->snapshot.captured = false;
	afp->snapshot.capacity = 0;
	afp->snapshot.count = 0;
	afp->snapshot.cursor = 0;
	mutex_unlock(&adev->dev_lock);
}

int aries_snapshot_read(struct aries_open_dev *adev, struct aries_open_file *afp,
			struct aries_snapshot_result *out)
{
	int ret;

	memset(out, 0, sizeof(*out));
	ret = mutex_lock_interruptible(&adev->dev_lock);
	if (ret < 0)
		return ret;

	if (!afp->snapshot.captured) {
		mutex_unlock(&adev->dev_lock);
		return -EINVAL;
	}

	if (afp->snapshot.cursor >= afp->snapshot.count) {
		out->eos = true;
	} else {
		out->eos = false;
		out->info = afp->snapshot.entries[afp->snapshot.cursor++];
	}

	mutex_unlock(&adev->dev_lock);
	return 0;
}
