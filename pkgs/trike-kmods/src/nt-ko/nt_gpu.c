// SPDX-License-Identifier: GPL-2.0-only
/*
 * Trike-GPU paravirtual Vulkan RPC transport for LiberNT (nt.ko).
 * Uses the 80 MiB IVSHMEM GPU slice (0x0B000000..0x10000000) for batched
 * Vulkan RPCs and optional 256 MiB GPU staging heap (0x10000000..0x20000000)
 * mapped directly into Ring-3 Windows processes (zero syscalls, zero copies!).
 *
 * Slot allocation:
 *   Slots 0 .. FKI_GPU_MAX_SLOTS-2 (0..2): claimable for exclusive Ring-3 direct mapping.
 *   Slot FKI_GPU_MAX_SLOTS-1 (3): always reserved for kernel nt_gpu_rpc() / DISCONNECT.
 *
 * NOTE: nt_world_upcall runs on NT's kernel stack, so nt_gpu_rpc/map stay
 * ultra-lightweight (no usleep_range / hrtimer / mutex_lock slowpaths).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/atomic.h>
#include <linux/jiffies.h>
#include <linux/string.h>
#include <linux/errno.h>
#include <asm/barrier.h>
#include <asm/processor.h>
#include "../fki-ko/fki.h"
#include "../seamless/fki_seamless.h"
#include "nt_gpu.h"

static void *nt_gpu_va;
static u64 nt_gpu_pa;
static void *nt_gpu_heap_va;
static u64 nt_gpu_heap_pa;
static atomic_t nt_gpu_slot_busy[FKI_GPU_MAX_SLOTS];
static atomic_t nt_gpu_direct_owner[FKI_GPU_MAX_SLOTS];
static atomic_t nt_gpu_rr = ATOMIC_INIT(0);
static int nt_gpu_ready;

int nt_gpu_init(void)
{
	u32 i;
	for (i = 0; i < FKI_GPU_MAX_SLOTS; i++) {
		atomic_set(&nt_gpu_slot_busy[i], 0);
		atomic_set(&nt_gpu_direct_owner[i], 0);
	}

	if (fki_ivshmem_slice(FKI_IVSHMEM_GPU_OFF, (unsigned long)FKI_IVSHMEM_GPU_SIZE,
			      &nt_gpu_pa, &nt_gpu_va) != 0) {
		pr_info("nt: gpu IVSHMEM slice unavailable (no ivshmem)\n");
		nt_gpu_va = NULL;
		nt_gpu_ready = 0;
		return 0;
	}
	if (fki_ivshmem_slice(FKI_IVSHMEM_GPU_HEAP_OFF, (unsigned long)FKI_IVSHMEM_GPU_HEAP_SIZE,
			      &nt_gpu_heap_pa, &nt_gpu_heap_va) != 0) {
		nt_gpu_heap_pa = 0;
		nt_gpu_heap_va = NULL;
	}
	nt_gpu_ready = 1;
	pr_info("nt: Trike-GPU IVSHMEM slice ready pa=0x%llx size=%llu MiB heap_pa=0x%llx heap=%llu MiB\n",
		(unsigned long long)nt_gpu_pa,
		(unsigned long long)(FKI_IVSHMEM_GPU_SIZE >> 20),
		(unsigned long long)nt_gpu_heap_pa,
		nt_gpu_heap_pa ? (unsigned long long)(FKI_IVSHMEM_GPU_HEAP_SIZE >> 20) : 0ULL);
	return 0;
}

void nt_gpu_exit(void)
{
	nt_gpu_ready = 0;
	nt_gpu_va = NULL;
	nt_gpu_pa = 0;
	nt_gpu_heap_va = NULL;
	nt_gpu_heap_pa = 0;
}

int nt_gpu_map(struct nt_fki_gpu_map_req *req)
{
	struct fki_gpu_shm_hdr *hdr;
	struct fki_gpu_slot_hdr *slot;
	u32 i;

	if (!req)
		return -EINVAL;
	if (!nt_gpu_ready || !nt_gpu_va) {
		req->status = -ENODEV;
		return -ENODEV;
	}
	hdr = (struct fki_gpu_shm_hdr *)nt_gpu_va;
	if (req->op == 0) {
		if (READ_ONCE(hdr->magic) != FKI_GPU_SHM_MAGIC ||
		    READ_ONCE(hdr->host_ready) != 1U) {
			req->status = -ENODEV;
			return -ENODEV;
		}
		if (req->client_id == 0) {
			req->status = -EINVAL;
			return -EINVAL;
		}
		/* Reserve last slot (FKI_GPU_MAX_SLOTS - 1) for kernel RPC / DISCONNECT */
		for (i = 0; i + 1U < FKI_GPU_MAX_SLOTS; i++) {
			if (atomic_cmpxchg(&nt_gpu_direct_owner[i], 0, (int)req->client_id) == 0) {
				while (atomic_cmpxchg(&nt_gpu_slot_busy[i], 0, 1) != 0)
					cpu_relax();
				slot = (struct fki_gpu_slot_hdr *)((u8 *)nt_gpu_va + FKI_GPU_SLOTS_OFF +
								   (u64)i * FKI_GPU_SLOT_STRIDE);
				WRITE_ONCE(slot->state, FKI_GPU_SLOT_IDLE);
				slot->client_id = req->client_id;
				slot->req_len = 0;
				slot->resp_len = 0;
				slot->status = 0;
				slot->flags = 0;
				smp_wmb();

				req->slot_idx  = i;
				req->hdr_pa    = nt_gpu_pa;
				req->slot_pa   = nt_gpu_pa + FKI_GPU_SLOTS_OFF + (u64)i * FKI_GPU_SLOT_STRIDE;
				req->slot_size = FKI_GPU_SLOT_STRIDE;
				if (nt_gpu_heap_pa) {
					req->heap_off  = (u64)i * FKI_GPU_HEAP_PER_SLOT;
					req->heap_pa   = nt_gpu_heap_pa + req->heap_off;
					req->heap_size = FKI_GPU_HEAP_PER_SLOT;
				} else {
					req->heap_off  = 0;
					req->heap_pa   = 0;
					req->heap_size = 0;
				}
				req->status = 0;
				pr_info("nt: Trike-GPU direct Ring-3 slot %u claimed by cid=%u (slot_pa=0x%llx heap_pa=0x%llx)\n",
					i, req->client_id,
					(unsigned long long)req->slot_pa,
					(unsigned long long)req->heap_pa);
				return 0;
			}
		}
		req->status = -EBUSY;
		return -EBUSY;
	} else if (req->op == 1) {
		i = req->slot_idx;
		if (i + 1U >= FKI_GPU_MAX_SLOTS) {
			req->status = -EINVAL;
			return -EINVAL;
		}
		if (atomic_read(&nt_gpu_direct_owner[i]) != (int)req->client_id) {
			req->status = -EPERM;
			return -EPERM;
		}
		slot = (struct fki_gpu_slot_hdr *)((u8 *)nt_gpu_va + FKI_GPU_SLOTS_OFF +
						   (u64)i * FKI_GPU_SLOT_STRIDE);
		/* Wait briefly if host is mid-processing before resetting to IDLE */
		if (READ_ONCE(slot->state) == FKI_GPU_SLOT_REQ) {
			unsigned long dl = jiffies + msecs_to_jiffies(2000);
			while (READ_ONCE(slot->state) == FKI_GPU_SLOT_REQ && time_before(jiffies, dl))
				cpu_relax();
		}
		WRITE_ONCE(slot->state, FKI_GPU_SLOT_IDLE);
		smp_mb();
		atomic_set(&nt_gpu_slot_busy[i], 0);
		atomic_set(&nt_gpu_direct_owner[i], 0);
		req->status = 0;
		pr_info("nt: Trike-GPU direct Ring-3 slot %u released by cid=%u\n", i, req->client_id);
		return 0;
	}

	req->status = -EINVAL;
	return -EINVAL;
}

int nt_gpu_rpc(struct nt_fki_gpu_rpc_req *req)
{
	struct fki_gpu_shm_hdr *hdr;
	struct fki_gpu_slot_hdr *slot;
	u8 *payload;
	u32 idx, spins = 0;
	unsigned long deadline;

	if (!req)
		return -EINVAL;
	req->resp_len = 0;
	if (!nt_gpu_ready || !nt_gpu_va) {
		req->status = -ENODEV;
		return -ENODEV;
	}
	hdr = (struct fki_gpu_shm_hdr *)nt_gpu_va;
	if (READ_ONCE(hdr->magic) != FKI_GPU_SHM_MAGIC ||
	    READ_ONCE(hdr->host_ready) != 1U) {
		req->status = -ENODEV;
		return -ENODEV;
	}
	if (req->req_len > FKI_GPU_MAX_PAYLOAD || req->resp_cap > FKI_GPU_MAX_PAYLOAD) {
		req->status = -EMSGSIZE;
		return -EMSGSIZE;
	}

	/* Claim a free non-direct IVSHMEM slot (last slot is always non-direct) */
	idx = (u32)atomic_inc_return(&nt_gpu_rr) % FKI_GPU_MAX_SLOTS;
	for (;;) {
		if (atomic_read(&nt_gpu_direct_owner[idx]) == 0 &&
		    atomic_cmpxchg(&nt_gpu_slot_busy[idx], 0, 1) == 0) {
			if (atomic_read(&nt_gpu_direct_owner[idx]) == 0)
				break;
			atomic_set(&nt_gpu_slot_busy[idx], 0);
		}
		idx = (idx + 1U) % FKI_GPU_MAX_SLOTS;
		cpu_relax();
	}

	slot = (struct fki_gpu_slot_hdr *)((u8 *)nt_gpu_va + FKI_GPU_SLOTS_OFF +
					   (u64)idx * FKI_GPU_SLOT_STRIDE);
	payload = (u8 *)slot + FKI_GPU_SLOT_HDR_BYTES;

	if (READ_ONCE(slot->state) != FKI_GPU_SLOT_IDLE) {
		WRITE_ONCE(slot->state, FKI_GPU_SLOT_IDLE);
		smp_wmb();
	}

	if (req->req_len > 0 && req->req_buf)
		memcpy(payload, (const void *)(unsigned long)req->req_buf, req->req_len);
	slot->client_id = req->client_id;
	slot->req_len   = req->req_len;
	slot->resp_len  = 0;
	slot->status    = 0;
	slot->flags     = req->flags;
	smp_wmb();
	WRITE_ONCE(slot->state, FKI_GPU_SLOT_REQ);

	deadline = jiffies + msecs_to_jiffies(15000);
	while (READ_ONCE(slot->state) != FKI_GPU_SLOT_RESP) {
		if (time_after(jiffies, deadline) ||
		    READ_ONCE(hdr->host_ready) != 1U) {
			WRITE_ONCE(slot->state, FKI_GPU_SLOT_IDLE);
			atomic_set(&nt_gpu_slot_busy[idx], 0);
			req->status = -ETIMEDOUT;
			return -ETIMEDOUT;
		}
		cpu_relax();
		if ((++spins & 0x3FFFFU) == 0)
			fki_yield();
	}

	smp_rmb();
	req->status = slot->status;
	req->resp_len = slot->resp_len;
	if (req->resp_len > req->resp_cap)
		req->resp_len = req->resp_cap;
	if (req->resp_len > 0 && req->resp_buf)
		memcpy((void *)(unsigned long)req->resp_buf, payload, req->resp_len);

	smp_mb();
	WRITE_ONCE(slot->state, FKI_GPU_SLOT_IDLE);
	atomic_set(&nt_gpu_slot_busy[idx], 0);
	return req->status;
}
