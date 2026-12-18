/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Low-level x86_64 assembly helpers for FKI:
 *  - fki_run_on_stack(fn, arg, top): run fn(arg) on an alternate Linux-compliant stack
 *  - fki_early_ret(): IBT-safe early return trampoline for kprobe fault interception
 */
#include <linux/linkage.h>
#include <asm/nospec-branch.h>
#include <asm/unwind_hints.h>

	.text

/* void fki_run_on_stack(void (*fn)(void *), void *arg, void *top) */
SYM_FUNC_START(fki_run_on_stack)
	pushq	%rbp
	movq	%rsp, %rbp
	movq	%rdi, %rax		/* fn */
	movq	%rsi, %rdi		/* arg */
	movq	%rdx, %rsp		/* top (page-aligned -> 16-byte aligned) */
	CALL_NOSPEC rax
	movq	%rbp, %rsp
	popq	%rbp
	RET
SYM_FUNC_END(fki_run_on_stack)

/* Early return target for kprobe pre_handlers (page_fault_oops / die). */
SYM_FUNC_START(fki_early_ret)
	RET
SYM_FUNC_END(fki_early_ret)

/* Early return target that makes the probed function return 1 (fixup_exception). */
SYM_FUNC_START(fki_ret1)
	movl	$1, %eax
	RET
SYM_FUNC_END(fki_ret1)
