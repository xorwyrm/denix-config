// SPDX-License-Identifier: APSL-2.0
/* Per-CPU world switch between Linux and hosted XNU on x86_64 (see world_x86.S). */
#pragma once
#include "../fki-ko/fki.h"

#define XNU_MAX_CPUS 8

struct xnu_world_x86 {
	unsigned long long linux_regs[8];	/* 0: rbx, rbp, r12, r13, r14, r15, rsp, irq_cookie */
	unsigned long long xnu_regs[7];		/* 64: rbx, rbp, r12, r13, r14, r15, rsp */
	unsigned long long linux_fs_base;	/* 120: Linux task's MSR_FS_BASE (user TLS) */
	unsigned long long xnu_fs_base;		/* 128: XNU CPU's cpu_data_t base (%fs:) */
	struct fki_pac_keys linux_keys;		/* 136: placeholder for FKI ABI symmetry */
	struct fki_pac_keys xnu_keys;		/* 224 */
};

_Static_assert(__builtin_offsetof(struct xnu_world_x86, xnu_regs) == 64, "xnu_world_x86 layout");
_Static_assert(__builtin_offsetof(struct xnu_world_x86, linux_fs_base) == 120, "xnu_world_x86 layout");
_Static_assert(__builtin_offsetof(struct xnu_world_x86, xnu_fs_base) == 128, "xnu_world_x86 layout");
_Static_assert(__builtin_offsetof(struct xnu_world_x86, linux_keys) == 136, "xnu_world_x86 layout");
_Static_assert(__builtin_offsetof(struct xnu_world_x86, xnu_keys) == 224, "xnu_world_x86 layout");

struct xnu_cpu_state {
	struct xnu_world_x86 w;			/* offset 0: world_x86.S indexes directly here */
	int xnu_cpu_idx;			/* 0..ncpus-1 */
	int linux_cpu;				/* pinned Linux CPU */
	void *kthread;				/* kthread handle for APs */
	volatile unsigned long start_flag;	/* 1 once BSP called CPU_START */
	unsigned long start_cdp;		/* cpu_data_t * for linux64_slave_entry */
	volatile unsigned long active;		/* 1 while executing in XNU world */
} __attribute__((aligned(64)));

_Static_assert(__builtin_offsetof(struct xnu_cpu_state, w) == 0, "xnu_cpu_state.w at offset 0");

extern struct xnu_cpu_state xnu_cpu_states[XNU_MAX_CPUS];
extern struct xnu_cpu_state *xnu_linux_to_cpu[256];

/* Run fn(arg) in the XNU world on current pinned CPU. Returns 0 if fn returned, 1 if aborted. */
long xnu_world_call(unsigned long fn, unsigned long arg);
/* Upcall entry invoked by XNU (rdi=call, rsi=a1, rdx=a2). */
unsigned long xnu_world_upcall(unsigned long call, unsigned long a1, unsigned long a2);
/* Fault abort target: restores Linux FS_BASE and exits xnu_world_call with 1. */
void xnu_world_fault_abort(void);
/* Linux-world handler implemented in xnu_main.c: return 0 to resume XNU, nonzero to end run. */
long xnu_hook(unsigned long stage, unsigned long a1, unsigned long a2);
