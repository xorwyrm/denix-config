// SPDX-License-Identifier: APSL-2.0
/*
 * Per-CPU x86_64 world switch between Linux and hosted XNU.
 *
 * Linux keeps MSR_GS_BASE untouched in Ring 0 so Linux fault/exception handlers
 * and %gs:pcpu_hot+12(%rip) (raw_smp_processor_id()) always remain valid.
 * Hosted XNU keeps its per-CPU cpu_data_t in MSR_FS_BASE.
 */

#define MSR_FS_BASE 0xc0000100

.macro LOAD_XNU_CPU dst, tmp32, tmp64
	movl	%gs:pcpu_hot+12(%rip), \tmp32
	leaq	xnu_linux_to_cpu(%rip), \dst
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

/* long xnu_world_call(unsigned long fn, unsigned long arg) */
	.globl	xnu_world_call
	.type	xnu_world_call, @function
xnu_world_call:
	endbr64
	LOAD_XNU_CPU %r11, %r10d, %r10
	movq	%rbx, 0(%r11)
	movq	%rbp, 8(%r11)
	movq	%r12, 16(%r11)
	movq	%r13, 24(%r11)
	movq	%r14, 32(%r11)
	movq	%r15, 40(%r11)
	movq	%rsp, 48(%r11)

	movq	%rdi, %r12		/* fn */
	movq	%rsi, %r13		/* arg */

	leaq	224(%r11), %rdi		/* foreign keys */
	leaq	136(%r11), %rsi		/* saved Linux keys */
	call	fki_enter		/* no preemption, no IRQs, user FPU saved */

	LOAD_XNU_CPU %r11, %r10d, %r10
	movq	%rax, 56(%r11)		/* irq cookie */

	/* Save Linux MSR_FS_BASE, load XNU MSR_FS_BASE */
	READ_FS_BASE 120(%r11)
	WRITE_FS_BASE 128(%r11)

	movq	%r13, %rdi		/* arg */
	call	*%r12			/* enter XNU */

	/* fn returned normally */
	xorl	%r12d, %r12d
	jmp	.Lleave_from_xnu

	.globl	xnu_world_fault_abort
	.type	xnu_world_fault_abort, @function
xnu_world_fault_abort:
	endbr64
	movl	$1, %r12d
.Lleave_from_xnu:
	LOAD_XNU_CPU %r11, %r10d, %r10
	READ_FS_BASE 128(%r11)
	WRITE_FS_BASE 120(%r11)
	jmp	.Lleave_linux

.Labort_from_upcall:
	movl	$1, %r12d
.Lleave_linux:
	LOAD_XNU_CPU %r11, %r10d, %r10
	movq	48(%r11), %rsp		/* restore Linux rsp */
	movq	56(%r11), %rdi		/* irq cookie */
	leaq	136(%r11), %rsi		/* saved Linux keys */
	call	fki_leave

	LOAD_XNU_CPU %r11, %r10d, %r10
	movq	%r12, %rax		/* return 0 or 1 */
	movq	0(%r11), %rbx
	movq	8(%r11), %rbp
	movq	16(%r11), %r12
	movq	24(%r11), %r13
	movq	32(%r11), %r14
	movq	40(%r11), %r15
	ret
	.size	xnu_world_call, . - xnu_world_call

/* unsigned long xnu_world_upcall(unsigned long call, unsigned long a1, unsigned long a2) */
	.globl	xnu_world_upcall
	.type	xnu_world_upcall, @function
xnu_world_upcall:
	endbr64
	LOAD_XNU_CPU %r11, %r10d, %r10
	movq	%rbx, 64(%r11)
	movq	%rbp, 72(%r11)
	movq	%r12, 80(%r11)
	movq	%r13, 88(%r11)
	movq	%r14, 96(%r11)
	movq	%r15, 104(%r11)
	movq	%rsp, 112(%r11)

	movq	%rdi, %r12		/* call */
	movq	%rsi, %r13		/* a1 */
	movq	%rdx, %r14		/* a2 */

	/*
	 * Switch onto current kthread's REAL Linux stack (w.linux_regs[6] = 48(%r11))
	 * if we are currently on XNU's stack! Keeps on_thread_stack() == TRUE so
	 * schedule_hrtimeout_range, BTRFS/dm-crypt/NVMe, and Linux hardirq_stack
	 * all work natively without sleeping on per-CPU fki_alt_stack.
	 */
	movq	48(%r11), %rax
	subq	%rsp, %rax
	cmpq	$16384, %rax
	jb	.Lxnu_keep_rsp
	movq	48(%r11), %rsp
	subq	$128, %rsp
.Lxnu_keep_rsp:
	andq	$-16, %rsp

	/* Save XNU MSR_FS_BASE, restore Linux MSR_FS_BASE */
	READ_FS_BASE 128(%r11)
	WRITE_FS_BASE 120(%r11)

	movq	%r12, %rdi
	movq	%r13, %rsi
	movq	%r14, %rdx
	call	xnu_hook
	testq	%rax, %rax
	jnz	.Labort_from_upcall

	/* Restore XNU MSR_FS_BASE and callee-saved regs */
	LOAD_XNU_CPU %r11, %r10d, %r10
	WRITE_FS_BASE 128(%r11)

	movq	112(%r11), %rsp
	movq	64(%r11), %rbx
	movq	72(%r11), %rbp
	movq	80(%r11), %r12
	movq	88(%r11), %r13
	movq	96(%r11), %r14
	movq	104(%r11), %r15
	xorl	%eax, %eax
	ret
	.size	xnu_world_upcall, . - xnu_world_upcall
