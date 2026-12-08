/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Shared narrow upcall ABI between Linux nt.ko, PE32+ hal_fki.dll, and FKI_HOSTED LiberNT.
 * Plain integer types only; no Linux or NT kernel headers required.
 */
#ifndef _NT_FKI_ABI_H
#define _NT_FKI_ABI_H

#define NT_FKI_ABI_VERSION 2

/* Upcall numbers invoked by hal_fki.dll -> nt_world_upcall(call, a1, a2, &ret) */
enum {
	NT_FKI_CALL_LOG       = 1,	/* a1 = const char *str, a2 = len */
	NT_FKI_CALL_COUNTER   = 2,	/* returns TSC counter in *ret */
	NT_FKI_CALL_FREQ      = 3,	/* returns TSC Hz in *ret */
	NT_FKI_CALL_WALLCLOCK = 4,	/* a1 = u64 *sec_out, a2 = u64 *nsec_out */
	NT_FKI_CALL_IDLE      = 5,	/* a1 = max_ns (returns 0, or aborts if stop requested) */
	NT_FKI_CALL_YIELD     = 6,	/* yield to Linux scheduler */
	NT_FKI_CALL_HALT      = 7,	/* a1 = reason code; cleanly exits nt_world_call */
	NT_FKI_CALL_MILESTONE = 8,	/* a1 = milestone id, a2 = detail */
	NT_FKI_CALL_SYNC_PML4 = 9,	/* mirror nt_pml4[495..503] into Linux init_top_pgt */
	NT_FKI_CALL_FLUSH_TLB = 10,	/* flush host TLB */
	NT_FKI_CALL_DISK_SIZE = 11,	/* returns paravirtual disk size in bytes in *ret */
	NT_FKI_CALL_DISK_RW   = 12,	/* a1 = struct nt_fki_disk_req * */
	NT_FKI_CALL_CHAN_READ  = 13,	/* a1 = buf, a2 = len; returns bytes read in *ret */
	NT_FKI_CALL_CHAN_WRITE = 14,	/* a1 = buf, a2 = len */
	NT_FKI_CALL_SET_PF_CB  = 15,	/* a1 = KiFkiPageFault MS-x64 entry VA */
	NT_FKI_CALL_RING3_RUN  = 16,	/* a1 = struct nt_ring3_ctx *; returns exit_kind in *ret */
	NT_FKI_CALL_INPUT_READ = 17,	/* a1 = buf, a2 = max_len; returns evdev bytes read in *ret */
	NT_FKI_CALL_FB_INFO    = 18,	/* a1 = struct nt_fki_fb_info * */
	NT_FKI_CALL_CHAN1_READ  = 19,	/* a1 = buf, a2 = len; returns bytes read from chan1 in *ret */
	NT_FKI_CALL_CHAN1_WRITE = 20,	/* a1 = buf, a2 = len; writes to chan1 */
	NT_FKI_CALL_HOSTCALL    = 21,	/* a1 = struct nt_fki_hostcall_req * -> fki_dom_hostcall() */
	NT_FKI_CALL_WINSURF_WRITE = 22,	/* a1 = struct nt_fki_winsurf_req * -> copy into /dev/fki-nt-winsurf */
	NT_FKI_CALL_WINSURF_INFO  = 23,	/* returns /dev/fki-nt-winsurf pool size in bytes in *ret */
	NT_FKI_CALL_NET_INFO      = 24,	/* a1 = struct nt_fki_net_info * */
	NT_FKI_CALL_NET_TX        = 25,	/* a1 = raw eth frame, a2 = len */
	NT_FKI_CALL_NET_RX        = 26,	/* a1 = dst buf, a2 = max_len; returns len in *ret */
	NT_FKI_CALL_GPU_RPC       = 27,	/* a1 = struct nt_fki_gpu_rpc_req * */
	NT_FKI_CALL_GPU_MAP       = 28,	/* a1 = struct nt_fki_gpu_map_req * (claim/release Ring-3 direct slot) */
	NT_FKI_CALL_CPU_COUNT     = 29,	/* returns active NT vCPU count in *ret */
	NT_FKI_CALL_START_AP      = 30,	/* a1 = struct nt_fki_start_ap_req *; returns 1 on success */
	NT_FKI_CALL_SEND_IPI      = 31,	/* a1 = target NT CPU bitmask, a2 = kind/irql */
	NT_FKI_CALL_MEM_ALLOC     = 32,	/* a1 = struct nt_fki_mem_chunk *arr, a2 = max_chunks; *ret = count */
	NT_FKI_CALL_MEM_FREE      = 33,	/* a1 = 2 MiB-aligned PA, a2 = size (2 MiB); *ret = 1 on success */
};

/* Dynamic shared RAM layout in PML4[509] PDPT[254..255] */
#define NT_DYN_META_MAGIC     0x544E594452414D31ULL /* "TNYDRAM1" */
#define NT_DYN_META_BASE      0xfffffebf80000000ULL /* PDPT[254] + 0x00000: 4 KiB shared control block */
#define NT_DYN_BITMAP_VA      0xfffffebf80010000ULL /* PDPT[254] + 0x10000: 16 KiB ChunkOwned (1 bit / 2 MiB, 256 GiB) */
#define NT_DYN_EXEC_VA        0xfffffebf80100000ULL /* PDPT[254] + 0x100000: sparse ExecClean bitmap */
#define NT_DYN_PFN_VA         0xfffffebfc0000000ULL /* PDPT[255]: 1 GiB sparse MI_PFN[Frame] (40B/frame -> 100 GiB PA) */
#define NT_DYN_MAX_FRAME      26214400ULL           /* 100 GiB max PFN (26,214,400 * 40 = 1,048,576,000 < 1 GiB) */
#define NT_DYN_MAX_PA         (NT_DYN_MAX_FRAME << 12)
#define NT_DYN_CHUNK_SHIFT    21U
#define NT_DYN_CHUNK_BYTES    (1ULL << NT_DYN_CHUNK_SHIFT) /* 2 MiB */
#define NT_DYN_CHUNK_FRAMES   (NT_DYN_CHUNK_BYTES >> 12)   /* 512 frames */

struct nt_fki_mem_chunk {
	uint64_t pa;
	uint64_t size;
};

struct nt_dyn_mem_meta {
	uint64_t magic;
	uint64_t pfn_va;
	uint64_t exec_clean_va;
	uint64_t chunk_bitmap_va;
	uint64_t max_frame;
	uint64_t host_total_bytes;
	uint64_t soft_max_mb;
	uint64_t init_mb;
	volatile int64_t reclaim_req_chunks;
	volatile int64_t reclaim_done_chunks;
	volatile int64_t cur_dyn_chunks;
	volatile int64_t cur_free_pages;
	volatile int64_t total_grows;
	volatile int64_t total_shrinks;
	volatile uint64_t boot_chunk_count;
};

struct nt_fki_net_info {
	uint8_t  mac[6];
	uint16_t mtu;
	uint32_t link_up;
	uint32_t rx_pending;
};

struct nt_fki_winsurf_req {
	uint64_t offset;
	uint64_t buf;
	uint64_t len;
};

struct nt_fki_hostcall_req {
	uint64_t req_buf;
	uint64_t req_len;
	uint64_t resp_buf;
	uint64_t resp_max;
	int64_t  result;
};

struct nt_fki_fb_info {
	uint64_t pa;
	uint64_t size;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t bpp;
};

#define NT_R3_EXIT_SYSCALL   1
#define NT_R3_EXIT_EXCEPTION 2
#define NT_R3_EXIT_IRQ       3

struct nt_ring3_ctx {
	uint64_t rax;		/* 0x00 */
	uint64_t rbx;		/* 0x08 */
	uint64_t rcx;		/* 0x10 */
	uint64_t rdx;		/* 0x18 */
	uint64_t rsi;		/* 0x20 */
	uint64_t rdi;		/* 0x28 */
	uint64_t rbp;		/* 0x30 */
	uint64_t r8;		/* 0x38 */
	uint64_t r9;		/* 0x40 */
	uint64_t r10;		/* 0x48 */
	uint64_t r11;		/* 0x50 */
	uint64_t r12;		/* 0x58 */
	uint64_t r13;		/* 0x60 */
	uint64_t r14;		/* 0x68 */
	uint64_t r15;		/* 0x70 */
	uint64_t rip;		/* 0x78 */
	uint64_t rsp;		/* 0x80 */
	uint64_t rflags;	/* 0x88 */
	uint64_t gs_base;	/* 0x90: user TEB (loaded into GS_BASE via swapgs) */
	uint64_t fs_base;	/* 0x98: user FS_BASE */
	uint64_t cr3;		/* 0xa0: user process DirectoryTableBase */
	uint64_t exit_kind;	/* 0xa8: 1=SYSCALL, 2=EXCEPTION, 3=IRQ */
	uint64_t trapno;	/* 0xb0 */
	uint64_t err;		/* 0xb8 */
	uint64_t cr2;		/* 0xc0 */
	uint64_t xstate_ptr;	/* 0xc8: 64B-aligned 3072B XSAVE/FXSAVE area */
};

#define NT_FKI_MILESTONE_HAL_PROC_INIT   1
#define NT_FKI_MILESTONE_KD_INIT0        2
#define NT_FKI_MILESTONE_HAL_INIT_PHASE0 3
#define NT_FKI_MILESTONE_MM_PHASE0_DONE  4
#define NT_FKI_MILESTONE_HAL_INIT_PHASE1 5
#define NT_FKI_MILESTONE_CM_INIT1_DONE   6
#define NT_FKI_MILESTONE_IO_INIT_DONE    7
#define NT_FKI_MILESTONE_PHASE1_DONE     8
#define NT_FKI_MILESTONE_USER_LAUNCHED   9
#define NT_FKI_MILESTONE_USER_SYSCALL    10

#define IOCTL_FKI_GPU_RPC 0x00222400U /* CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS) */
#define IOCTL_FKI_GPU_MAP 0x00222404U /* CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_ANY_ACCESS) */

struct nt_fki_gpu_map_req {
	uint32_t op;        /* 0 = claim direct slot, 1 = release direct slot */
	uint32_t client_id;
	uint32_t slot_idx;
	int32_t  status;
	uint64_t hdr_pa;    /* 4 KiB physical addr of fki_gpu_shm_hdr */
	uint64_t slot_pa;   /* 16 MiB physical addr of fki_gpu_slot_hdr + payload */
	uint64_t slot_size;
	uint64_t heap_pa;   /* 64 MiB physical addr of staging heap (0 if unavailable) */
	uint64_t heap_off;  /* offset inside IVSHMEM GPU heap slice */
	uint64_t heap_size;
};

struct fki_gpu_user_map {
	uint32_t client_id;
	uint32_t slot_idx;
	int32_t  status;
	uint32_t flags;
	uint64_t hdr_va;    /* Ring-3 VA of fki_gpu_shm_hdr (4 KiB) */
	uint64_t slot_va;   /* Ring-3 VA of fki_gpu_slot_hdr + payload (16 MiB) */
	uint64_t slot_size;
	uint64_t heap_va;   /* Ring-3 VA of staging heap (64 MiB, 0 if unavailable) */
	uint64_t heap_off;  /* byte offset inside IVSHMEM GPU heap slice */
	uint64_t heap_size;
};

struct nt_fki_gpu_rpc_req {
	uint32_t client_id;
	uint32_t req_len;
	uint32_t resp_cap;
	uint32_t resp_len;
	uint64_t req_buf;
	uint64_t resp_buf;
	int32_t  status;
	uint32_t flags;
};

struct fki_gpu_user_rpc {
	uint64_t req_va;
	uint32_t req_len;
	uint32_t resp_cap;
	uint64_t resp_va;
	uint32_t resp_len;
	int32_t  status;
};

struct nt_fki_disk_req {
	uint64_t offset;
	uint64_t buf;
	uint64_t len;
	uint32_t is_write;
	uint32_t status;
};

/*
 * Passed by nt.ko to HalFkiBind(struct nt_fki_bind_args *args) before KiSystemStartup,
 * and queried by FKI_HOSTED ntoskrnl via HalGetEnvironmentVariableEx("FKI_BOOT_INFO", ...).
 */
struct nt_fki_bind_args {
	uint64_t abi_version;
	uint64_t upcall_fn;
	uint64_t boot_root_pa;		/* Physical address of NT's private PML4 inside nt_ram */
	uint64_t linux_cr3;		/* Host Linux CR3 saved at nt_world_call */
	uint64_t fn_KeSetTimeIncrement;
	uint64_t fn_KeUpdateSystemTime;
	uint64_t fn_KiFkiDeliverSwi;
	uint64_t tss_sp0_ptr;		/* Host TSS.sp0 pointer for Ring 3 -> Ring 0 exceptions */
	uint32_t stop_at_hal_init0;
	uint32_t stop_at_phase1;
	uint32_t has_disk;
	uint32_t reserved;
};


struct nt_fki_start_ap_req {
	uint32_t proc_num;
	uint32_t reserved;
	uint64_t rip;
	uint64_t rsp;
	uint64_t rcx;
	uint64_t pcr_va;
	uint64_t cr3;
};

#endif
