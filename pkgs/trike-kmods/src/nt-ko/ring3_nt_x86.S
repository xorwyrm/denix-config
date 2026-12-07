// SPDX-License-Identifier: GPL-2.0-only
/*
 * Per-CPU Zero-VM-Exit Ring 3 execution engine for hosted Windows NT x86_64.
 * Supports up to NT_MAX_CPUS (8) concurrent NT vCPUs using per-CPU struct nt_cpu_state
 * and per-CPU LSTAR syscall entry stubs.
 */

#define NT_CPU_STATE_SZ 0x4400

.macro LOAD_NT_CPU dst, tmp32, tmp64
	movl	%gs:pcpu_hot+12(%rip), \tmp32
	leaq	nt_linux_to_cpu(%rip), \dst
	movq	(\dst, \tmp64, 8), \dst
.endm

#define NT_RDMSR_OFF(msr, base, off) \
	movl	$(msr), %ecx ; \
	rdmsr ; \
	shlq	$32, %rdx ; \
	orq	%rdx, %rax ; \
	movq	%rax, off(base)

#define NT_WRMSR_OFF(msr, base, off) \
	movq	off(base), %rax ; \
	movq	%rax, %rdx ; \
	shrq	$32, %rdx ; \
	movl	$(msr), %ecx ; \
	wrmsr

#define NT_WRMSR_REG(msr, reg) \
	movq	reg, %rax ; \
	movq	%rax, %rdx ; \
	shrq	$32, %rdx ; \
	movl	$(msr), %ecx ; \
	wrmsr

	.data
	.balign 16
	.globl nt_r3_idt
nt_r3_idt:
	.space 256 * 16

	.balign 8
	.globl nt_r3_idtr
nt_r3_idtr:
	.word 256 * 16 - 1
	.quad 0

	.section .rodata
	.balign 8
	.globl nt_r3_syscall_entries
nt_r3_syscall_entries:
	.quad nt_r3_syscall_entry_0
	.quad nt_r3_syscall_entry_1
	.quad nt_r3_syscall_entry_2
	.quad nt_r3_syscall_entry_3
	.quad nt_r3_syscall_entry_4
	.quad nt_r3_syscall_entry_5
	.quad nt_r3_syscall_entry_6
	.quad nt_r3_syscall_entry_7

	.text

/* Save Linux LSTAR/SFMASK/KERNEL_GS_BASE/IDTR and arm this CPU's NT SYSCALL entry once */
	.globl nt_r3_arm_msrs
	.type nt_r3_arm_msrs, @function
nt_r3_arm_msrs:
	endbr64
	LOAD_NT_CPU %r11, %r10d, %r10
	cmpq	$0, 360(%r11)		/* r3_msrs_armed */
	jne	1f
	sidt	376(%r11)		/* r3_host_idtr */
	NT_RDMSR_OFF(0xc0000102, %r11, 312)	/* r3_host_kgs_base */
	NT_RDMSR_OFF(0xc0000082, %r11, 320)	/* r3_host_lstar */
	NT_RDMSR_OFF(0xc0000084, %r11, 328)	/* r3_host_fmask */
	NT_WRMSR_OFF(0xc0000082, %r11, 368)	/* r3_syscall_entry (per-CPU!) */
	movq	$0x44700, %r8
	NT_WRMSR_REG(0xc0000084, %r8)
	movq	$1, 360(%r11)
1:
	ret
	.size nt_r3_arm_msrs, . - nt_r3_arm_msrs

/* Restore Linux LSTAR/SFMASK/KERNEL_GS_BASE before running any Linux code */
	.globl nt_r3_disarm_msrs
	.type nt_r3_disarm_msrs, @function
nt_r3_disarm_msrs:
	endbr64
	LOAD_NT_CPU %r11, %r10d, %r10
	cmpq	$0, 360(%r11)		/* r3_msrs_armed */
	je	1f
	NT_WRMSR_OFF(0xc0000082, %r11, 320)	/* r3_host_lstar */
	NT_WRMSR_OFF(0xc0000084, %r11, 328)	/* r3_host_fmask */
	NT_WRMSR_OFF(0xc0000102, %r11, 312)	/* r3_host_kgs_base */
	movq	$0, 360(%r11)
1:
	ret
	.size nt_r3_disarm_msrs, . - nt_r3_disarm_msrs

/*
 * Fast zero-VM-exit Ring 3 entry (called directly from NT Ring 0 world):
 *   uint64_t nt_ring3_enter_fast(struct nt_ring3_ctx *ctx)
 */
	.globl nt_ring3_enter_fast
	.type nt_ring3_enter_fast, @function
nt_ring3_enter_fast:
	endbr64
	pushq	%rbx
	pushq	%rbp
	pushq	%r12
	pushq	%r13
	pushq	%r14
	pushq	%r15
	subq	$8, %rsp

	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%rsp, 288(%r11)		/* r3_host_rsp */
	movq	%rdi, 336(%r11)		/* r3_ctx_ptr */
	movq	%rdi, %r12

	/* Validate canonical user RIP, RSP, GS_BASE, FS_BASE before wrmsr/lidt/iretq */
	movq	0x78(%r12), %rax
	shlq	$16, %rax
	sarq	$16, %rax
	cmpq	0x78(%r12), %rax
	jne	.Lr3_noncanon
	movq	0x80(%r12), %rax
	shlq	$16, %rax
	sarq	$16, %rax
	cmpq	0x80(%r12), %rax
	jne	.Lr3_noncanon
	movq	0x90(%r12), %rax
	shlq	$16, %rax
	sarq	$16, %rax
	cmpq	0x90(%r12), %rax
	jne	.Lr3_noncanon
	movq	0x98(%r12), %rax
	shlq	$16, %rax
	sarq	$16, %rax
	cmpq	0x98(%r12), %rax
	jne	.Lr3_noncanon

	/* Restore user x87/SSE/AVX/AVX-512 state BEFORE switching IDT (so Linux IDT handles any fault) */
	movq	0xc8(%r12), %rsi
	testq	%rsi, %rsi
	jz	.Lr3_no_xrstor
	movq	%cr4, %rax
	testl	$0x40000, %eax
	jz	.Lr3_fxrstor
	xorl	%ecx, %ecx
	xgetbv
	andl	$0xe7, %eax
	xorl	%edx, %edx
	xrstor64 (%rsi)
	jmp	.Lr3_no_xrstor
.Lr3_fxrstor:
	fxrstor64 (%rsi)
.Lr3_no_xrstor:

	/* Swap Linux TSS.sp0 -> this CPU's NT Ring 0 exception stack */
	movq	280(%r11), %rsi		/* r3_tss_sp0_ptr */
	movq	(%rsi), %rax
	movq	%rax, 304(%r11)		/* r3_host_tss_sp0 */
	movq	440(%r11), %rax		/* exc_stack_top */
	movq	%rax, (%rsi)

	/* Load user TEB into KERNEL_GS_BASE (becomes GS_BASE after swapgs) and user FS_BASE */
	NT_WRMSR_REG(0xc0000102, 0x90(%r12))
	NT_WRMSR_REG(0xc0000100, 0x98(%r12))

	/* Only reload CR3 when user CR3 differs from current NT CR3 */
	movq	%cr3, %rax
	movq	%rax, 296(%r11)		/* r3_saved_nt_cr3 */
	movq	0xa0(%r12), %rdx
	cmpq	%rdx, %rax
	je	1f
	movq	%rdx, %cr3
1:
	/* Install shared read-only Ring 3 IDT right before IRETQ */
	lidt	nt_r3_idtr(%rip)

	/* Build Ring 3 IRETQ frame */
	pushq	$0x2b
	pushq	0x80(%r12)
	movq	0x88(%r12), %rax
	andq	$~0x3000, %rax
	orq	$0x202, %rax
	pushq	%rax
	pushq	$0x33
	pushq	0x78(%r12)

	/* Load all user GPRs */
	movq	0x00(%r12), %rax
	movq	0x08(%r12), %rbx
	movq	0x10(%r12), %rcx
	movq	0x18(%r12), %rdx
	movq	0x20(%r12), %rsi
	movq	0x28(%r12), %rdi
	movq	0x30(%r12), %rbp
	movq	0x38(%r12), %r8
	movq	0x40(%r12), %r9
	movq	0x48(%r12), %r10
	movq	0x50(%r12), %r11
	movq	0x60(%r12), %r13
	movq	0x68(%r12), %r14
	movq	0x70(%r12), %r15
	movq	0x58(%r12), %r12

	swapgs
	iretq

.Lr3_noncanon:
	movq	$2, 0xa8(%r12)		/* NT_R3_EXIT_EXCEPTION */
	movq	$13, 0xb0(%r12)		/* #GP */
	movq	$0, 0xb8(%r12)		/* err=0 */
	movq	$2, %rax
	addq	$8, %rsp
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbp
	popq	%rbx
	ret
	.size nt_ring3_enter_fast, . - nt_ring3_enter_fast

	.globl nt_ring3_enter_asm
	.type nt_ring3_enter_asm, @function
nt_ring3_enter_asm:
	endbr64
	jmp	nt_ring3_enter_fast
	.size nt_ring3_enter_asm, . - nt_ring3_enter_asm

/* Per-CPU SYSCALL LSTAR entry stubs (zero register clobbers, zero %gs scratch hacks!) */
.macro NT_SYSCALL_ENTRY_CPU idx
	.balign 32
nt_r3_syscall_entry_\idx:
	swapgs
	cld
	movq	%rax, nt_cpu_states + (\idx * NT_CPU_STATE_SZ) + 344(%rip)
	leaq	nt_cpu_states + (\idx * NT_CPU_STATE_SZ)(%rip), %rax
	jmp	nt_r3_syscall_common
.endm

NT_SYSCALL_ENTRY_CPU 0
NT_SYSCALL_ENTRY_CPU 1
NT_SYSCALL_ENTRY_CPU 2
NT_SYSCALL_ENTRY_CPU 3
NT_SYSCALL_ENTRY_CPU 4
NT_SYSCALL_ENTRY_CPU 5
NT_SYSCALL_ENTRY_CPU 6
NT_SYSCALL_ENTRY_CPU 7

/* Common SYSCALL entry: %rax = struct nt_cpu_state *, user %rax saved in 344(%rax) */
nt_r3_syscall_common:
	movq	%rbx, 352(%rax)		/* save user %rbx in r3_scratch_rbx */
	movq	336(%rax), %rbx		/* %rbx = ctx */

	movq	%rcx, 0x10(%rbx)
	movq	%rdx, 0x18(%rbx)
	movq	%rsi, 0x20(%rbx)
	movq	%rdi, 0x28(%rbx)
	movq	%rbp, 0x30(%rbx)
	movq	%r8,  0x38(%rbx)
	movq	%r9,  0x40(%rbx)
	movq	%r10, 0x48(%rbx)
	movq	%r11, 0x50(%rbx)
	movq	%r12, 0x58(%rbx)
	movq	%r13, 0x60(%rbx)
	movq	%r14, 0x68(%rbx)
	movq	%r15, 0x70(%rbx)
	movq	%rcx, 0x78(%rbx)	/* user RIP */
	movq	%rsp, 0x80(%rbx)	/* user RSP */
	movq	%r11, 0x88(%rbx)	/* user RFLAGS */

	movq	344(%rax), %rdx		/* user %rax */
	movq	%rdx, 0x00(%rbx)
	movq	352(%rax), %rdx		/* user %rbx */
	movq	%rdx, 0x08(%rbx)
	movq	$1,   0xa8(%rbx)	/* NT_R3_EXIT_SYSCALL */

	lock incq nt_r3_syscalls(%rip)

	movq	%rax, %r11		/* keep st in %r11 */
	movq	288(%r11), %rsp		/* switch off user RSP onto NT kernel stack BEFORE xsave */
	lidt	376(%r11)		/* restore Linux host IDT BEFORE xsave */
	movq	0xc8(%rbx), %rsi
	testq	%rsi, %rsi
	jz	.Lr3_sys_no_xsave
	movq	%cr4, %rdx
	testl	$0x40000, %edx
	jz	.Lr3_sys_fxsave
	xorl	%ecx, %ecx
	xgetbv
	andl	$0xe7, %eax
	xorl	%edx, %edx
	xsave64	(%rsi)
	jmp	.Lr3_sys_no_xsave
.Lr3_sys_fxsave:
	fxsave64 (%rsi)
.Lr3_sys_no_xsave:
	jmp	nt_r3_exit_fast

/* Common IDT entry from Ring 3 (running on this CPU's per-CPU exc_stack) */
nt_r3_idt_common:
	swapgs
	cld
	pushq	%rax
	pushq	%rbx
	pushq	%rcx
	LOAD_NT_CPU %rcx, %eax, %rax	/* %rcx = st (clobbers %rax, %rcx) */
	movq	336(%rcx), %rax		/* %rax = ctx */

	movq	16(%rsp), %rbx		/* user %rax */
	movq	%rbx, 0x00(%rax)
	movq	 8(%rsp), %rbx		/* user %rbx */
	movq	%rbx, 0x08(%rax)
	movq	 0(%rsp), %rbx		/* user %rcx */
	movq	%rbx, 0x10(%rax)
	addq	$24, %rsp		/* now 0(%rsp) = vec */

	movq	%rdx, 0x18(%rax)
	movq	%rsi, 0x20(%rax)
	movq	%rdi, 0x28(%rax)
	movq	%rbp, 0x30(%rax)
	movq	%r8,  0x38(%rax)
	movq	%r9,  0x40(%rax)
	movq	%r10, 0x48(%rax)
	movq	%r11, 0x50(%rax)
	movq	%r12, 0x58(%rax)
	movq	%r13, 0x60(%rax)
	movq	%r14, 0x68(%rax)
	movq	%r15, 0x70(%rax)

	movq	%rcx, %r11		/* %r11 = st */

	movq	 0(%rsp), %r12		/* vector */
	movq	%r12, 0xb0(%rax)
	movq	 8(%rsp), %rdx		/* err */
	movq	%rdx, 0xb8(%rax)
	movq	16(%rsp), %rdx		/* rip */
	movq	%rdx, 0x78(%rax)
	movq	32(%rsp), %rdx		/* rflags */
	movq	%rdx, 0x88(%rax)
	movq	40(%rsp), %rdx		/* rsp */
	movq	%rdx, 0x80(%rax)
	movq	%cr2, %rdx
	movq	%rdx, 0xc0(%rax)

	lidt	376(%r11)		/* restore Linux host IDT BEFORE xsave */
	movq	0xc8(%rax), %rsi
	testq	%rsi, %rsi
	jz	.Lr3_idt_no_xsave
	movq	%cr4, %rdx
	testl	$0x40000, %edx
	jz	.Lr3_idt_fxsave
	xorl	%ecx, %ecx
	xgetbv
	andl	$0xe7, %eax
	xorl	%edx, %edx
	xsave64	(%rsi)
	jmp	.Lr3_idt_done_xsave
.Lr3_idt_fxsave:
	fxsave64 (%rsi)
.Lr3_idt_done_xsave:
	movq	336(%r11), %rax		/* reload ctx */
.Lr3_idt_no_xsave:

	cmpq	$0x2d, %r12
	je	.Lnt_r3_exception
	cmpq	$0x2c, %r12
	je	.Lnt_r3_exception

	cmpq	$32, %r12
	jae	nt_r3_forward_irq
	cmpq	$2, %r12
	je	nt_r3_forward_irq
	cmpq	$18, %r12
	je	nt_r3_forward_irq

.Lnt_r3_exception:
	movq	$2, 0xa8(%rax)		/* NT_R3_EXIT_EXCEPTION */

/* Zero-VM-exit fast return back to NT Ring 0; expects %r11 = struct nt_cpu_state * */
nt_r3_exit_fast:
	movq	288(%r11), %rsp		/* r3_host_rsp */

	/* Only reload CR3 if it differs from saved NT CR3 */
	movq	296(%r11), %rdx		/* r3_saved_nt_cr3 */
	movq	%cr3, %rax
	cmpq	%rdx, %rax
	je	1f
	movq	%rdx, %cr3
1:
	movq	280(%r11), %rsi		/* r3_tss_sp0_ptr */
	movq	304(%r11), %rax		/* r3_host_tss_sp0 */
	movq	%rax, (%rsi)

	lidt	376(%r11)		/* r3_host_idtr */

	/* Restore NT Ring 0 KPCR into MSR_FS_BASE (hardware-accelerated, 0 VM exits) */
	NT_WRMSR_OFF(0xc0000100, %r11, 72)

	movq	336(%r11), %rcx		/* r3_ctx_ptr */
	movq	0xa8(%rcx), %rax	/* return exit_kind */

	addq	$8, %rsp
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbp
	popq	%rbx
	ret

/*
 * External hardware IRQ (or Linux IPI kick!) while in Ring 3:
 * Temporarily restore full Linux state on THIS CPU, dispatch Linux's IDT[vec],
 * then re-arm NT state and return NT_R3_EXIT_IRQ (3).
 * Expects %r11 = st, %rax = ctx, %r12 = vector.
 */
nt_r3_forward_irq:
	movq	$3, 0xa8(%rax)		/* NT_R3_EXIT_IRQ */

	/*
	 * Switch onto this kthread's real Linux stack (w.linux_regs[6] = 48(%r11))
	 * BEFORE jumping to Linux's IDT handler! Otherwise Linux's on_thread_stack()
	 * returns FALSE on NT's kernel stack and refuses to switch to hardirq_stack,
	 * running nvme/r8169/btrfs/dm-crypt/__do_softirq directly on NT's stack!
	 */
	movq	48(%r11), %rsp		/* w.linux_rsp */
	subq	$128, %rsp
	andq	$-16, %rsp

	movq	256(%r11), %rax		/* w.linux_cr3 */
	movq	%rax, %cr3
	movq	272(%r11), %rax		/* w.linux_cr4 */
	movq	%cr4, %rdx
	cmpq	%rdx, %rax
	je	3f
	movq	%rax, %cr4
3:
	movq	280(%r11), %rsi		/* r3_tss_sp0_ptr */
	movq	304(%r11), %rax		/* r3_host_tss_sp0 */
	movq	%rax, (%rsi)

	lidt	376(%r11)		/* r3_host_idtr */
	call	nt_r3_disarm_msrs	/* clobbers %rax, %rcx, %rdx, %r10, %r11 */

	LOAD_NT_CPU %r11, %r10d, %r10
	NT_WRMSR_OFF(0xc0000100, %r11, 64)	/* Linux FS_BASE */

	/* Decode Linux IDT gate address for vector %r12 */
	movq	378(%r11), %rbx		/* r3_host_idtr.base (376 + 2) */
	shlq	$4, %r12
	addq	%r12, %rbx
	movzwq	0(%rbx), %rax
	movzwq	6(%rbx), %rcx
	shlq	$16, %rcx
	orq	%rcx, %rax
	movl	8(%rbx), %ecx
	shlq	$32, %rcx
	orq	%rcx, %rax

	movq	%rsp, %rcx		/* Linux kthread stack RSP (on_thread_stack() == TRUE!) */
	pushq	$0x18
	pushq	%rcx
	pushq	$0x002
	pushq	$0x10
	leaq	nt_r3_after_linux_irq(%rip), %rdx
	pushq	%rdx
	jmp	*%rax

nt_r3_after_linux_irq:
	cld
	call	nt_r3_arm_msrs
	LOAD_NT_CPU %r11, %r10d, %r10
	movq	%cr3, %rax
	movq	%rax, 256(%r11)		/* refresh w.linux_cr3 in case Linux switched mm */
	movq	272(%r11), %rax		/* w.linux_cr4 */
	andq	$~0x200800, %rax
	movq	%cr4, %rdx
	cmpq	%rdx, %rax
	je	4f
	movq	%rax, %cr4
4:
	NT_WRMSR_OFF(0xc0000100, %r11, 72)	/* NT KPCR FS_BASE */
	movq	296(%r11), %rax		/* r3_saved_nt_cr3 */
	movq	%rax, %cr3

	movq	288(%r11), %rsp		/* switch back to NT kernel stack (r3_host_rsp) */
	movq	$3, %rax		/* return NT_R3_EXIT_IRQ */
	addq	$8, %rsp
	popq	%r15
	popq	%r14
	popq	%r13
	popq	%r12
	popq	%rbp
	popq	%rbx
	ret

/* 256 per-vector IDT entry stubs (uniform 16-byte stride for nt_r3_idt_init) */
.macro NT_IDT_STUB_NOERR vec
	.balign 16
	pushq	$0
	pushq	$\vec
	jmp	nt_r3_idt_common
.endm

.macro NT_IDT_STUB_ERR vec
	.balign 16
	pushq	$\vec
	jmp	nt_r3_idt_common
.endm

	.globl nt_r3_idt_stubs
	.balign 16
nt_r3_idt_stubs:
	.set v, 0
	.rept 256
		.if (v == 8) || (v == 10) || (v == 11) || (v == 12) || (v == 13) || (v == 14) || (v == 17) || (v == 21) || (v == 29) || (v == 30)
			NT_IDT_STUB_ERR v
		.else
			NT_IDT_STUB_NOERR v
		.endif
		.set v, v + 1
	.endr
