/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WORLD_NT_X86_H
#define _WORLD_NT_X86_H

#include "nt_fki_abi.h"

#define NT_MAX_CPUS      8
#define NT_CPU_STATE_SZ  0x4400
#define NT_EXC_STACK_SZ  16384

struct nt_world_x86 {
	unsigned long long linux_regs[7];	/* 0: rbx, rbp, r12, r13, r14, r15, rsp */
	unsigned long long irq_cookie;		/* 56 */
	unsigned long long linux_fs_base;	/* 64: Linux MSR_FS_BASE */
	unsigned long long nt_fs_base;		/* 72: NT KPCR MSR_FS_BASE */
	unsigned long long linux_keys[11];	/* 80: struct fki_pac_keys (88 bytes) */
	unsigned long long nt_keys[11];		/* 168: struct fki_pac_keys (88 bytes) */
	unsigned long long linux_cr3;		/* 256: Linux CR3 */
	unsigned long long nt_cr3;		/* 264: active NT CR3 preserved across upcalls */
	unsigned long long linux_cr4;		/* 272: Linux CR4 saved across NT Ring 0 (SMAP cleared in NT) */
};

struct nt_host_idtr_packed {
	unsigned short limit;
	unsigned long long base;
} __attribute__((packed));

struct nt_cpu_state {
	struct nt_world_x86 w;			/* 0..279 */
	unsigned long long r3_tss_sp0_ptr;	/* 280 */
	unsigned long long r3_host_rsp;		/* 288 */
	unsigned long long r3_saved_nt_cr3;	/* 296 */
	unsigned long long r3_host_tss_sp0;	/* 304 */
	unsigned long long r3_host_kgs_base;	/* 312 */
	unsigned long long r3_host_lstar;	/* 320 */
	unsigned long long r3_host_fmask;	/* 328 */
	unsigned long long r3_ctx_ptr;		/* 336 */
	unsigned long long r3_scratch_rax;	/* 344 */
	unsigned long long r3_scratch_rbx;	/* 352 */
	unsigned long long r3_msrs_armed;	/* 360 */
	unsigned long long r3_syscall_entry;	/* 368 */
	struct nt_host_idtr_packed r3_host_idtr;/* 376..385 (10 bytes) */
	unsigned char _pad_idtr[6];		/* 386..391 */
	unsigned long long pf_mbox[6];		/* 392..439 */
	unsigned long long exc_stack_top;	/* 440 */
	unsigned int nt_cpu_idx;		/* 448 */
	int linux_cpu;				/* 452 */
	volatile unsigned int ipi_wake;		/* 456 */
	unsigned int pf_repeat;			/* 460 */
	unsigned long pf_last_far;		/* 464 */
	unsigned long pf_last_rip;		/* 472 */
	unsigned long pf_last_esr;		/* 480 */
	void *kthread;				/* 488 */
	volatile unsigned long ap_start_flag;	/* 496 */
	struct nt_fki_start_ap_req ap_req;	/* 504..551 */
	unsigned char _pad_pre_stack[1024 - 552]; /* pad to 1024 */
	unsigned char exc_stack[NT_EXC_STACK_SZ]; /* 1024..17407 (0x400..0x4400) */
} __attribute__((aligned(64)));

_Static_assert(__builtin_offsetof(struct nt_world_x86, linux_fs_base) == 64, "nt_world_x86 layout");
_Static_assert(__builtin_offsetof(struct nt_world_x86, nt_fs_base) == 72, "nt_world_x86 layout");
_Static_assert(__builtin_offsetof(struct nt_world_x86, linux_keys) == 80, "nt_world_x86 layout");
_Static_assert(__builtin_offsetof(struct nt_world_x86, nt_keys) == 168, "nt_world_x86 layout");
_Static_assert(__builtin_offsetof(struct nt_world_x86, linux_cr3) == 256, "nt_world_x86 layout");
_Static_assert(__builtin_offsetof(struct nt_world_x86, nt_cr3) == 264, "nt_world_x86 layout");
_Static_assert(__builtin_offsetof(struct nt_world_x86, linux_cr4) == 272, "nt_world_x86 layout");

_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_tss_sp0_ptr) == 280, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_host_rsp) == 288, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_saved_nt_cr3) == 296, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_host_tss_sp0) == 304, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_host_kgs_base) == 312, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_host_lstar) == 320, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_host_fmask) == 328, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_ctx_ptr) == 336, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_scratch_rax) == 344, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_scratch_rbx) == 352, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_msrs_armed) == 360, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_syscall_entry) == 368, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, r3_host_idtr) == 376, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, pf_mbox) == 392, "nt_cpu_state layout");
_Static_assert(__builtin_offsetof(struct nt_cpu_state, exc_stack_top) == 440, "nt_cpu_state layout");
_Static_assert(sizeof(struct nt_cpu_state) == NT_CPU_STATE_SZ, "nt_cpu_state size");

extern struct nt_cpu_state nt_cpu_states[NT_MAX_CPUS];
extern struct nt_cpu_state *nt_linux_to_cpu[256];
extern void * const nt_r3_syscall_entries[NT_MAX_CPUS];

long nt_world_call(unsigned long fn, unsigned long arg1, unsigned long arg2);
unsigned long nt_world_upcall(unsigned long call, unsigned long a1, unsigned long a2, unsigned long *ret_out);
void nt_world_fault_abort(void);
long nt_world_call_ms4(unsigned long fn, unsigned long a1, unsigned long a2, unsigned long a3, unsigned long a4);

void nt_pf_trampoline(void);
void nt_pf_trampoline_failed(unsigned long far, unsigned long esr,
			     unsigned long rip, unsigned int status);

struct nt_ring3_ctx;
extern unsigned char nt_r3_idt[256 * 16];
extern unsigned char nt_r3_idt_stubs[];
extern struct { unsigned short limit; unsigned long long base; } __attribute__((packed)) nt_r3_idtr;
unsigned long long nt_ring3_enter_asm(struct nt_ring3_ctx *ctx);

long nt_hook(unsigned long call, unsigned long a1, unsigned long a2, unsigned long *ret_out);

#endif
