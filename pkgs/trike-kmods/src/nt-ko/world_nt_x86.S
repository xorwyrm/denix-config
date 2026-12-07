// SPDX-License-Identifier: GPL-2.0-only
/*
 * Per-CPU x86_64 world switch between Linux (System V AMD64 ABI) and hosted
 * Windows NT (Microsoft x64 ABI, KPCR on MSR_FS_BASE, Linux MSR_GS_BASE untouched).
 * Supports up to NT_MAX_CPUS concurrent NT vCPUs pinned to isolated Linux CPUs.
 */

#define MSR_FS_BASE 0xc0000100

/*
 * Load current Linux CPU's struct nt_cpu_state * into \dst (clobbers \tmp32/\tmp64).
 * Linux %gs is never modified during NT Ring 0, so %gs:pcpu_hot+12(%rip) always
 * reads raw_smp_processor_id() in 1 instruction.
 */
.macro LOAD_NT_CPU dst, tmp32, tmp64
	movl	%gs:pcpu_hot+12(%rip), \tmp32
	leaq	nt_linux_to_cpu(%rip), \dst
	movq	(\dst, \tmp64, 8), \dst
.endm

.macro READ_FS_BASE dst
	movl	$MSR_FS_BASE, %ecx
	rdmsr
	shlq	$32, %rdx
	orq	%rdx, %rax
	movq	%rax, \dst
.endm

.macro WRITE_FS_BASE src
	movq	\src, %rax
	movq	%rax, %rdx
	shrq	$32, %rdx
	movl	$MSR_FS_BASE, %ecx
	wrmsr
.endm

	.text

/* long nt_world_call(unsigned long fn, unsigned long arg1, unsigned long arg2) */
	.globl	nt_world_call
	.type	nt_world_call, @function
nt_world_call:
	endbr64
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%rbx, 0(%r11)
	movq	%rbp, 8(%r11)
	movq	%r12, 16(%r11)
	movq	%r13, 24(%r11)
	movq	%r14, 32(%r11)
	movq	%r15, 40(%r11)
	movq	%rsp, 48(%r11)

	movq	%rdi, %r12		/* fn */
	movq	%rsi, %r13		/* arg1 -> MS x64 rcx */
	movq	%rdx, %r14		/* arg2 -> MS x64 rdx */

	leaq	168(%r11), %rdi		/* foreign keys */
	leaq	80(%r11), %rsi		/* saved Linux keys */
	call	fki_enter		/* no preemption, no IRQs, user FPU saved */

	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%rax, 56(%r11)		/* irq cookie */

	/* Cache current CPU's TSS.sp0 pointer once while preemption is disabled */
	call	fki_tss_sp0_ptr
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%rax, 280(%r11)		/* r3_tss_sp0_ptr */

	/* Save Linux CR3 and switch to initial NT CR3 (w.nt_cr3) */
	movq	%cr3, %rax
	movq	%rax, 256(%r11)
	movq	264(%r11), %rdx
	testq	%rdx, %rdx
	jz	.Lkeep_cr3_enter
	cmpq	%rdx, %rax
	je	.Lkeep_cr3_enter
	movq	%rdx, %cr3
.Lkeep_cr3_enter:

	/* Save Linux CR4 and clear SMAP (bit 21) + UMIP (bit 11) once for NT */
	movq	%cr4, %rax
	movq	%rax, 272(%r11)
	movq	%rax, %rdx
	andq	$~0x200800, %rdx
	cmpq	%rdx, %rax
	je	.Lno_cr4_enter
	movq	%rdx, %cr4
.Lno_cr4_enter:

	/* Arm Ring 3 SYSCALL MSRs (LSTAR/SFMASK/IDTR/KGS snapshot) once */
	call	nt_r3_arm_msrs

	/* Save Linux MSR_FS_BASE, load NT MSR_FS_BASE */
	LOAD_NT_CPU %r11, %r10d, %r10
	READ_FS_BASE 64(%r11)
	WRITE_FS_BASE 72(%r11)

	/* Align stack to 16 bytes + 32-byte MS x64 shadow space */
	andq	$-16, %rsp
	subq	$32, %rsp
	movq	%r13, %rcx		/* MS x64 arg1 */
	movq	%r14, %rdx		/* MS x64 arg2 */
	call	*%r12			/* enter NT */

	/* fn returned normally */
	xorl	%r12d, %r12d
	jmp	.Lleave_from_nt

	.globl	nt_world_fault_abort
nt_world_fault_abort:
	endbr64
	movl	$2, %r12d
.Lleave_from_nt:
	/* Disarm Ring 3 SYSCALL MSRs before returning to Linux */
	call	nt_r3_disarm_msrs

	LOAD_NT_CPU %r11, %r10d, %r10
	/* Restore Linux CR4 (re-enables SMAP/UMIP if host had them) */
	movq	272(%r11), %rdx
	movq	%cr4, %rax
	cmpq	%rdx, %rax
	je	0f
	movq	%rdx, %cr4
0:
	/* Ensure Linux CR3 is restored before leaving */
	movq	%cr3, %rax
	movq	256(%r11), %rdx
	cmpq	%rdx, %rax
	je	1f
	movq	%rdx, %cr3
1:
	READ_FS_BASE 72(%r11)
	WRITE_FS_BASE 64(%r11)
	jmp	.Lleave_linux

.Lhalt_from_upcall:
	movl	$1, %r12d
.Lleave_linux:
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	48(%r11), %rsp		/* restore Linux rsp */
	movq	56(%r11), %rdi		/* irq cookie */
	leaq	80(%r11), %rsi		/* saved Linux keys */
	call	fki_leave

	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%r12, %rax		/* return 0 (normal), 1 (halt), 2 (fault) */
	movq	0(%r11), %rbx
	movq	8(%r11), %rbp
	movq	16(%r11), %r12
	movq	24(%r11), %r13
	movq	32(%r11), %r14
	movq	40(%r11), %r15
	ret
	.size	nt_world_call, . - nt_world_call

/*
 * MS x64 entry:
 * unsigned long nt_world_upcall(rcx=call, rdx=a1, r8=a2, r9=ret_out)
 */
	.globl	nt_world_upcall
	.type	nt_world_upcall, @function
nt_world_upcall:
	endbr64
	/* Fast Path 1: NT_FKI_CALL_COUNTER (2) -> inline rdtsc_ordered (~5 ns, 0 VM exits) */
	cmpq	$2, %rcx
	je	.Lfast_counter

	/* Fast Path 2: NT_FKI_CALL_RING3_RUN (16) -> direct Ring 3 entry (0 VM exits!) */
	cmpq	$16, %rcx
	je	.Lfast_ring3_run

	pushq	%rbx
	pushq	%rbp
	pushq	%rdi
	pushq	%rsi
	pushq	%r12
	pushq	%r13
	pushq	%r14
	pushq	%r15
	subq	$168, %rsp
	movdqu	%xmm6,   0(%rsp)
	movdqu	%xmm7,  16(%rsp)
	movdqu	%xmm8,  32(%rsp)
	movdqu	%xmm9,  48(%rsp)
	movdqu	%xmm10, 64(%rsp)
	movdqu	%xmm11, 80(%rsp)
	movdqu	%xmm12, 96(%rsp)
	movdqu	%xmm13, 112(%rsp)
	movdqu	%xmm14, 128(%rsp)
	movdqu	%xmm15, 144(%rsp)

	movq	%rsp, %rbp		/* preserve NT stack pointer (with saved GPRs/XMM6..15) */
	movq	%rcx, %r12		/* call */
	movq	%rdx, %r13		/* a1 */
	movq	%r8,  %r14		/* a2 */
	movq	%r9,  %r15		/* ret_out */

	/*
	 * Switch onto current kthread's REAL Linux stack (w.linux_regs[6] = 48(%r11))
	 * if we are currently on NT's stack! Keeps on_thread_stack() == TRUE so
	 * schedule_hrtimeout_range, BTRFS/dm-crypt/NVMe, netif_rx, and hardirq_stack
	 * all work natively without sleeping on per-CPU fki_alt_stack.
	 */
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	48(%r11), %rax
	subq	%rsp, %rax
	cmpq	$16384, %rax
	jb	.Lnt_keep_rsp
	movq	48(%r11), %rsp
	subq	$128, %rsp
.Lnt_keep_rsp:
	andq	$-16, %rsp

	/* Disarm Ring 3 MSRs before entering Linux world */
	call	nt_r3_disarm_msrs

	/* Save NT CR3 + MSR_FS_BASE, restore Linux CR4 + CR3 + MSR_FS_BASE */
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	272(%r11), %rdx
	movq	%cr4, %rax
	cmpq	%rdx, %rax
	je	11f
	movq	%rdx, %cr4
11:
	movq	%cr3, %rax
	movq	%rax, 264(%r11)
	movq	256(%r11), %rdx
	cmpq	%rdx, %rax
	je	2f
	movq	%rdx, %cr3
2:
	READ_FS_BASE 72(%r11)
	WRITE_FS_BASE 64(%r11)

	/* System V ABI call: nt_hook(rdi=call, rsi=a1, rdx=a2, rcx=ret_out) */
	movq	%r12, %rdi
	movq	%r13, %rsi
	movq	%r14, %rdx
	movq	%r15, %rcx
	call	nt_hook
	testq	%rax, %rax
	jnz	.Lhalt_from_upcall

	/* Refresh linux_cr3 and TSS.sp0 pointer after Linux may have scheduled/yielded */
	call	fki_tss_sp0_ptr
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%rax, 280(%r11)		/* r3_tss_sp0_ptr */

	movq	%cr3, %rdx
	movq	%rdx, 256(%r11)

	/* Restore NT MSR_FS_BASE, NT CR3, clear CR4.(SMAP|UMIP), and re-arm Ring 3 MSRs */
	WRITE_FS_BASE 72(%r11)
	movq	264(%r11), %rax
	cmpq	%rdx, %rax
	je	3f
	movq	%rax, %cr3
3:
	movq	272(%r11), %rax
	andq	$~0x200800, %rax
	movq	%cr4, %rdx
	cmpq	%rdx, %rax
	je	31f
	movq	%rax, %cr4
31:
	call	nt_r3_arm_msrs

	movq	%rbp, %rsp		/* restore NT stack pointer (XMM6..15 + GPRs frame) */
	movdqu	  0(%rsp), %xmm6
	movdqu	 16(%rsp), %xmm7
	movdqu	 32(%rsp), %xmm8
	movdqu	 48(%rsp), %xmm9
	movdqu	 64(%rsp), %xmm10
	movdqu	 80(%rsp), %xmm11
	movdqu	 96(%rsp), %xmm12
	movdqu	112(%rsp), %xmm13
	movdqu	128(%rsp), %xmm14
	movdqu	144(%rsp), %xmm15
	addq	$168, %rsp
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rsi
	popq	%rdi
	popq	%rbp
	popq	%rbx
	xorl	%eax, %eax
	ret

.Lfast_counter:
	lfence
	rdtsc
	shlq	$32, %rdx
	orq	%rdx, %rax
	testq	%r9, %r9
	jz	.Lfc_done
	movq	%rax, (%r9)
.Lfc_done:
	xorl	%eax, %eax
	ret

.Lfast_ring3_run:
	testq	%rdx, %rdx
	jz	.Lfr3_null
	pushq	%rbx
	pushq	%rbp
	pushq	%rdi
	pushq	%rsi
	pushq	%r12
	pushq	%r13
	pushq	%r14
	pushq	%r15
	subq	$168, %rsp
	movdqu	%xmm6,    0(%rsp)
	movdqu	%xmm7,   16(%rsp)
	movdqu	%xmm8,   32(%rsp)
	movdqu	%xmm9,   48(%rsp)
	movdqu	%xmm10,  64(%rsp)
	movdqu	%xmm11,  80(%rsp)
	movdqu	%xmm12,  96(%rsp)
	movdqu	%xmm13, 112(%rsp)
	movdqu	%xmm14, 128(%rsp)
	movdqu	%xmm15, 144(%rsp)

	movq	%r9, %r15		/* save ret_out */
	movq	%rdx, %rdi		/* SysV arg1 = ctx */
	call	nt_ring3_enter_fast

	testq	%r15, %r15
	jz	.Lfr3_noret
	movq	%rax, (%r15)
.Lfr3_noret:
	movdqu	  0(%rsp), %xmm6
	movdqu	 16(%rsp), %xmm7
	movdqu	 32(%rsp), %xmm8
	movdqu	 48(%rsp), %xmm9
	movdqu	 64(%rsp), %xmm10
	movdqu	 80(%rsp), %xmm11
	movdqu	 96(%rsp), %xmm12
	movdqu	112(%rsp), %xmm13
	movdqu	128(%rsp), %xmm14
	movdqu	144(%rsp), %xmm15
	addq	$168, %rsp
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rsi
	popq	%rdi
	popq	%rbp
	popq	%rbx
.Lfr3_null:
	xorl	%eax, %eax
	ret
	.size	nt_world_upcall, . - nt_world_upcall

/*
 * System V entry:
 * long nt_world_call_ms4(rdi=fn, rsi=a1, rdx=a2, rcx=a3, r8=a4)
 */
	.globl	nt_world_call_ms4
	.type	nt_world_call_ms4, @function
nt_world_call_ms4:
	endbr64
	pushq	%rbp
	movq	%rsp, %rbp
	andq	$-16, %rsp
	subq	$32, %rsp
	movq	%rdi, %rax
	movq	%r8,  %r9
	movq	%rcx, %r8
	movq	%rsi, %rcx
	call	*%rax
	movq	%rbp, %rsp
	popq	%rbp
	ret
	.size	nt_world_call_ms4, . - nt_world_call_ms4

/*
 * Per-CPU reentrant page-fault trampoline entered via IRETQ from Linux exc_page_fault.
 * Copies per-CPU pf_mbox[0..5] onto the interrupted NT thread's own stack immediately.
 */
	.globl	nt_pf_trampoline
	.type	nt_pf_trampoline, @function
nt_pf_trampoline:
	endbr64
	subq	$8, %rsp		/* reserve slot for orig_rip (for final retq) */
	pushfq
	cld
	pushq	%rax
	pushq	%rcx
	pushq	%rdx
	pushq	%rsi
	pushq	%rdi
	pushq	%r8
	pushq	%r9
	pushq	%r10
	pushq	%r11
	pushq	%rbp

	/* Read per-CPU pf_mbox[0..5] at offset 392..439 */
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	392(%r11), %rax		/* pf_mbox[0] = orig_rip */
	movq	%rax, 88(%rsp)		/* fill reserved slot above pushfq + 10 regs (11*8=88) */
	pushq	432(%r11)		/* 24(%rbp): pf_mbox[5] = cb_va */
	pushq	424(%r11)		/* 16(%rbp): pf_mbox[4] = mode */
	pushq	416(%r11)		/*  8(%rbp): pf_mbox[3] = far */
	pushq	408(%r11)		/*  0(%rbp): pf_mbox[2] = esr */
	movq	%rsp, %rbp

	/* Align stack to 16 bytes and save volatile XMM0..XMM5 */
	andq	$-16, %rsp
	subq	$96, %rsp
	movdqa	%xmm0,  0(%rsp)
	movdqa	%xmm1, 16(%rsp)
	movdqa	%xmm2, 32(%rsp)
	movdqa	%xmm3, 48(%rsp)
	movdqa	%xmm4, 64(%rsp)
	movdqa	%xmm5, 80(%rsp)

	/* MS x64 call: KiFkiPageFault(rcx=esr, rdx=far, r8=mode, r9=0) */
	movq	 0(%rbp), %rcx		/* esr */
	movq	 8(%rbp), %rdx		/* far */
	movq	16(%rbp), %r8		/* mode */
	xorl	%r9d, %r9d
	movq	24(%rbp), %rax		/* cb_va */

	subq	$32, %rsp
	call	*%rax
	addq	$32, %rsp

	testl	%eax, %eax
	js	.Lpf_tramp_fail

	lock incq nt_pf_resolved_cnt(%rip)

	movdqa	 0(%rsp), %xmm0
	movdqa	16(%rsp), %xmm1
	movdqa	32(%rsp), %xmm2
	movdqa	48(%rsp), %xmm3
	movdqa	64(%rsp), %xmm4
	movdqa	80(%rsp), %xmm5

	movq	%rbp, %rsp
	addq	$32, %rsp		/* discard esr, far, mode, cb_va */
	popq	%rbp
	popq	%r11
	popq	%r10
	popq	%r9
	popq	%r8
	popq	%rdi
	popq	%rsi
	popq	%rdx
	popq	%rcx
	popq	%rax
	popfq
	retq				/* pops orig_rip and retries faulting instruction */

.Lpf_tramp_fail:
	/* Save status, restore Linux CR4/CR3/FS_BASE, log and abort cleanly */
	movl	%eax, %r12d		/* NTSTATUS */
	movq	 8(%rbp), %r13		/* far */
	movq	 0(%rbp), %r14		/* esr */
	movq	120(%rbp), %r15		/* orig_rip (32 + 88 = 120) */

	call	nt_r3_disarm_msrs
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	272(%r11), %rdx
	movq	%cr4, %rax
	cmpq	%rdx, %rax
	je	0f
	movq	%rdx, %cr4
0:
	movq	%cr3, %rax
	movq	256(%r11), %rdx
	cmpq	%rdx, %rax
	je	1f
	movq	%rdx, %cr3
1:
	READ_FS_BASE 72(%r11)
	WRITE_FS_BASE 64(%r11)

	/* Switch to Linux stack before calling C logging helper */
	movq	48(%r11), %rsp
	andq	$-16, %rsp
	movq	%r13, %rdi		/* far */
	movq	%r14, %rsi		/* esr */
	movq	%r15, %rdx		/* orig_rip */
	movl	%r12d, %ecx		/* status */
	call	nt_pf_trampoline_failed
	jmp	nt_world_fault_abort
	.size	nt_pf_trampoline, . - nt_pf_trampoline
