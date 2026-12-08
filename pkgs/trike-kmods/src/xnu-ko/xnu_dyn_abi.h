/* SPDX-License-Identifier: APSL-2.0 */
#ifndef _XNU_DYN_ABI_H
#define _XNU_DYN_ABI_H

#define LINUX64_CALL_MEM_ALLOC       40UL /* a1 = struct xnu_fki_mem_chunk *arr, a2 = max_chunks; ret = count */
#define LINUX64_CALL_MEM_FREE_PAGES  41UL /* a1 = uint64_t *pa_arr, a2 = count; ret = freed count */

/* All dynamic shared RAM tables live inside XNU's existing PML4[511] (window_l1 PDPT[352..481])! */
#define XNU_DYN_PDPT_FIRST    352U
#define XNU_DYN_PDPT_LAST     481U
#define XNU_DIRECT_BASE       0xffffffd800000000ULL /* PDPT[352..479]: 128 GiB direct physmap (4 KiB PTEs) */
#define XNU_DIRECT_BYTES      (128ULL << 30)
#define XNU_DYN_PVH_VA        0xfffffff800000000ULL /* PDPT[480]: 1 GiB sparse pv_head_table (32B/page -> 128 GiB PA) */
#define XNU_DYN_ATTR_VA       0xfffffff840000000ULL /* PDPT[481] + 0x0000000: 32 MiB sparse pmap_phys_attributes */
#define XNU_DYN_PVLOCK_VA     0xfffffff842000000ULL /* PDPT[481] + 0x2000000: 4 MiB sparse pv_lock_table */
#define XNU_DYN_META_VA       0xfffffff844000000ULL /* PDPT[481] + 0x4000000: 4 KiB shared control block */
#define XNU_DYN_BITMAP_VA     0xfffffff844010000ULL /* PDPT[481] + 0x4010000: 16 KiB ChunkOwned (1 bit / 2 MiB) */

#define XNU_DYN_META_MAGIC    0x584E554452414D31ULL
#define XNU_DYN_MAX_FRAME     33554432ULL
#define XNU_DYN_MAX_PA        (XNU_DYN_MAX_FRAME << 12)
#define XNU_DYN_CHUNK_SHIFT   21U
#define XNU_DYN_CHUNK_BYTES   (1ULL << XNU_DYN_CHUNK_SHIFT)
#define XNU_DYN_CHUNK_FRAMES  512U
#define XNU_BOOT_MAX_CHUNKS   96U

struct xnu_fki_mem_chunk {
	unsigned long long pa;
	unsigned long long size;
};

struct xnu_dyn_mem_meta {
	unsigned long long magic;
	unsigned long long pml4_510_desc; /* unused now, kept for ABI compat */
	unsigned long long direct_base;
	unsigned long long direct_bytes;
	unsigned long long pvh_va;
	unsigned long long attr_va;
	unsigned long long pvlock_va;
	unsigned long long chunk_bitmap_va;
	unsigned long long max_frame;
	unsigned long long host_total_bytes;
	unsigned long long soft_max_mb;
	unsigned long long init_mb;
	volatile long long reclaim_req_pages;
	volatile long long reclaim_done_pages;
	volatile long long cur_dyn_pages;
	volatile long long cur_free_pages;
	volatile long long total_grow_pages;
	volatile long long total_shrink_pages;
	unsigned long long boot_chunk_count;
	unsigned long long boot_chunk_pa[XNU_BOOT_MAX_CHUNKS];
};


struct xnu_fki_mem_alloc_req {
	unsigned long long chunks_pa[16];
	unsigned int       want_chunks;
	unsigned int       got_chunks;
};

struct xnu_fki_mem_free_req {
	unsigned long long pages_pa[256]; /* 0 on return => freed back to Linux */
	unsigned int       count;
	unsigned int       freed;
};

#endif
