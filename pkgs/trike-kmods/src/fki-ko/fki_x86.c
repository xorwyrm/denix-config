// SPDX-License-Identifier: GPL-2.0-only
/*
 * Foreign kernel interface, version 5: native x86_64 (Ring 0) multi-domain backend.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/bitmap.h>
#include <linux/delay.h>
#include <linux/efi.h>
#include <linux/gfp.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/irqflags.h>
#include <linux/kprobes.h>
#include <linux/memremap.h>
#include <linux/mm.h>
#include <linux/mmu_context.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/preempt.h>
#include <linux/printk.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/task_stack.h>
#include <linux/shrinker.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <asm/cpufeature.h>
#include <asm/fpu/api.h>
#include <asm/msr.h>
#include <asm/page.h>
#include <asm/pgtable.h>
#include <asm/processor.h>
#include <asm/special_insns.h>
#include <asm/tlbflush.h>
#include <asm/trapnr.h>
#include <asm/tsc.h>

void fki_run_on_stack(void (*fn)(void *), void *arg, void *top);
void fki_early_ret(void);
NOKPROBE_SYMBOL(fki_early_ret);
void fki_ret1(void);
NOKPROBE_SYMBOL(fki_ret1);

unsigned long fki_caps(void)
{
	/* Native Ring-0 x86_64 multi-domain host: no ARM PAC, no execute-only PTEs. */
	return FKI_CAP_MULTIDOMAIN;
}
EXPORT_SYMBOL(fki_caps);

int fki_cpu_id(void)
{
	return smp_processor_id();
}
EXPORT_SYMBOL(fki_cpu_id);

static u64 *p_init_top_pgt;
static int fki_resolve(void);

void fki_pml4_copy_upper(void *dst_pml4)
{
	const u64 *src;

	fki_resolve();
	src = p_init_top_pgt ? p_init_top_pgt : (const u64 *)__va(read_cr3_pa());
	memcpy((u64 *)dst_pml4 + 256, src + 256, 256 * sizeof(u64));
}
EXPORT_SYMBOL(fki_pml4_copy_upper);

void *fki_tss_sp0_ptr(void)
{
	return &this_cpu_ptr(&cpu_tss_rw)->x86_tss.sp0;
}
EXPORT_SYMBOL(fki_tss_sp0_ptr);

/*
 * Out-of-tree symbol resolution (once via kprobe on kallsyms_lookup_name).
 */
typedef int (*set_memory_fn)(unsigned long addr, int numpages);
typedef struct page *(*alloc_contig_fn)(unsigned long nr_pages, gfp_t gfp, int nid, nodemask_t *nodemask);
typedef void (*free_contig_fn)(unsigned long pfn, unsigned long nr_pages);
static alloc_contig_fn p_alloc_contig;
static free_contig_fn p_free_contig;
struct cma;
static struct cma **p_cma_area;
static struct page *(*p_cma_alloc)(struct cma *, unsigned long, unsigned int, bool);
static bool (*p_cma_release)(struct cma *, const struct page *, unsigned long);
static set_memory_fn p_set_memory_x, p_set_memory_nx;
static void (*p_flush_tlb_all)(void);
static unsigned long p_stext, p_end;
static int (*p_efi_mem_type)(unsigned long);
static u64 *p_init_top_pgt;
static void (*p_arch_sync_kernel_mappings)(unsigned long start, unsigned long end);
static struct list_head *p_pgd_list;
static spinlock_t *p_pgd_lock;

static int fki_resolve(void)
{
	static unsigned long (*lookup)(const char *);
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };

	if (p_set_memory_x)
		return 0;
	if (!lookup) {
		if (register_kprobe(&kp))
			return -ENOENT;
		lookup = (void *)kp.addr;
		unregister_kprobe(&kp);
	}
	p_set_memory_x = (set_memory_fn)lookup("set_memory_x");
	p_set_memory_nx = (set_memory_fn)lookup("set_memory_nx");
	p_alloc_contig = (alloc_contig_fn)lookup("alloc_contig_pages_noprof");
	if (!p_alloc_contig)
		p_alloc_contig = (alloc_contig_fn)lookup("alloc_contig_pages");
	p_free_contig = (free_contig_fn)lookup("free_contig_range");
	p_cma_area = (struct cma **)lookup("dma_contiguous_default_area");
	p_cma_alloc = (void *)lookup("cma_alloc");
	p_cma_release = (void *)lookup("cma_release");
	p_flush_tlb_all = (void *)lookup("flush_tlb_all");
	p_stext = lookup("_stext");
	p_end = lookup("_end");
	p_efi_mem_type = (void *)lookup("efi_mem_type");
	p_init_top_pgt = (u64 *)lookup("init_top_pgt");
	p_arch_sync_kernel_mappings = (void *)lookup("arch_sync_kernel_mappings");
	if (!p_arch_sync_kernel_mappings)
		p_arch_sync_kernel_mappings = (void *)lookup("sync_global_pgds");
	p_pgd_list = (struct list_head *)lookup("pgd_list");
	p_pgd_lock = (spinlock_t *)lookup("pgd_lock");
	return p_set_memory_x && p_set_memory_nx ? 0 : -ENOENT;
}

int fki_region_alloc(unsigned long size, struct fki_region *r)
{
	unsigned long n = PAGE_ALIGN(size) >> PAGE_SHIFT;
	void *va;
	int err;

	err = fki_resolve();
	if (err)
		return err;
	va = vzalloc(n << PAGE_SHIFT);
	if (!va)
		return -ENOMEM;
	err = p_set_memory_x((unsigned long)va, n);
	if (err) {
		vfree(va);
		return err;
	}
	r->va = va;
	r->pa = page_to_phys(vmalloc_to_page(va));
	r->size = n << PAGE_SHIFT;
	r->handle = NULL;
	return 0;
}
EXPORT_SYMBOL(fki_region_alloc);

void fki_region_free(struct fki_region *r)
{
	p_set_memory_nx((unsigned long)r->va, r->size >> PAGE_SHIFT);
	vfree(r->va);
}
EXPORT_SYMBOL(fki_region_free);

void fki_fpsimd_forget(void)
{
	kernel_fpu_begin_mask(KFPU_387 | KFPU_MXCSR);
	kernel_fpu_end();
}

void fki_arch_leave_mm(void)
{
	leave_mm();
}

unsigned long fki_enter(const struct fki_pac_keys *foreign, struct fki_pac_keys *saved)
{
	unsigned long flags;

	(void)foreign;
	preempt_disable();
	fki_fpsimd_forget();
	local_irq_save(flags);
	leave_mm();
	if (saved)
		memset(saved, 0, sizeof(*saved));
	return flags;
}
EXPORT_SYMBOL(fki_enter);

void fki_leave(unsigned long cookie, const struct fki_pac_keys *saved)
{
	(void)saved;
	local_irq_restore(cookie);
	preempt_enable();
}
EXPORT_SYMBOL(fki_leave);

int fki_pac_swap(const struct fki_pac_keys *load, struct fki_pac_keys *save)
{
	(void)load;
	if (save)
		memset(save, 0, sizeof(*save));
	return 0;
}
EXPORT_SYMBOL(fki_pac_swap);

fki_u64 fki_counter_frequency(void)
{
	unsigned int khz = tsc_khz ? tsc_khz : cpu_khz;

	return (fki_u64)khz * 1000ULL;
}
EXPORT_SYMBOL(fki_counter_frequency);

fki_u64 fki_counter(void)
{
	return rdtsc_ordered();
}
EXPORT_SYMBOL(fki_counter);

/* ---- multi-domain foreign kernel fault dispatch ---- */

#define FKI_MAX_FAULT_SLOTS 8

struct fki_fault_slot {
	unsigned long lo;
	unsigned long hi;
	int (*handler)(unsigned long far, unsigned long esr, void *regs);
	struct fki_domain *dom;
};

static struct fki_fault_slot fki_fault_slots[FKI_MAX_FAULT_SLOTS];
static DEFINE_MUTEX(fki_fault_lock);
static int fki_fault_active;

static inline bool fki_in_range(unsigned long addr, unsigned long lo, unsigned long hi)
{
	return addr >= lo && addr < hi;
}

static int fki_pf_pre(struct kprobe *p, struct pt_regs *kregs)
{
	struct pt_regs *regs = (struct pt_regs *)kregs->di;
	unsigned long error_code = kregs->si;
	unsigned long address = kregs->dx;
	unsigned long rip;
	int i;

	if (!regs || user_mode(regs))
		return 0;
	rip = instruction_pointer(regs);
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		int (*h)(unsigned long, unsigned long, void *) = smp_load_acquire(&fki_fault_slots[i].handler);
		unsigned long lo, hi;

		if (!h)
			continue;
		lo = READ_ONCE(fki_fault_slots[i].lo);
		hi = READ_ONCE(fki_fault_slots[i].hi);
		if (!fki_in_range(address, lo, hi) && !fki_in_range(rip, lo, hi))
			continue;
		if (h(address, error_code, regs) == 0) {
			instruction_pointer_set(kregs, (unsigned long)fki_early_ret);
			return 1;
		}
	}
	return 0;
}
NOKPROBE_SYMBOL(fki_pf_pre);

/*
 * On bare-metal AMD CPUs (unlike Intel Macs or KVM with ignore_msrs=1),
 * XNU, closed-source Apple kexts, or NT drivers can execute rdmsr/wrmsr
 * on Intel-only MSRs (e.g. MSR_IA32_MISC_ENABLE 0x1a0 in XNU
 * commpage_init_cpu_capabilities), causing a Ring-0 #GP (err == 0).
 * Emulate faulting rdmsr as 0 and ignore faulting wrmsr, matching KVM's
 * ignore_msrs=1 semantics.
 */
static atomic_t fki_msr_gp_warns = ATOMIC_INIT(0);

static int fki_try_emulate_msr_gp(struct pt_regs *regs, unsigned long err)
{
	unsigned long rip = instruction_pointer(regs);
	u8 insn[2];

	if (err != 0)
		return 0;
	if (copy_from_kernel_nofault(insn, (const void *)rip, sizeof(insn)) != 0)
		return 0;
	if (insn[0] != 0x0f)
		return 0;
	if (insn[1] == 0x32) { /* rdmsr */
		if (atomic_inc_return(&fki_msr_gp_warns) <= 32)
			pr_warn("fki: emulated unsupported rdmsr %#x -> 0 at %#lx\n",
				(u32)regs->cx, rip);
		regs->ax = 0;
		regs->dx = 0;
		instruction_pointer_set(regs, rip + 2);
		return 1;
	}
	if (insn[1] == 0x30) { /* wrmsr */
		if (atomic_inc_return(&fki_msr_gp_warns) <= 32)
			pr_warn("fki: ignored unsupported wrmsr %#x = %#lx:%#lx at %#lx\n",
				(u32)regs->cx, regs->dx, regs->ax, rip);
		instruction_pointer_set(regs, rip + 2);
		return 1;
	}
	return 0;
}
NOKPROBE_SYMBOL(fki_try_emulate_msr_gp);

/*
 * Traps other than #PF (#UD, #GP, #DE, ...) taken in foreign kernel code.
 * Claiming them in fixup_exception() makes Linux's trap code return at once.
 * The die() hook below catches them too late: do_trap() goes on to signal the
 * vCPU kthread, and show_signal()'s print_vma_addr() dereferences its NULL mm.
 */
static int fki_fixup_pre(struct kprobe *p, struct pt_regs *kregs)
{
	struct pt_regs *regs = (struct pt_regs *)kregs->di;
	int trapnr = (int)kregs->si;
	unsigned long err = kregs->dx;
	unsigned long rip;
	int i;

	if (!regs || user_mode(regs) || trapnr == X86_TRAP_PF)
		return 0;
	rip = instruction_pointer(regs);
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		int (*h)(unsigned long, unsigned long, void *) = smp_load_acquire(&fki_fault_slots[i].handler);

		if (!h || !fki_in_range(rip, READ_ONCE(fki_fault_slots[i].lo), READ_ONCE(fki_fault_slots[i].hi)))
			continue;
		if (trapnr == X86_TRAP_GP && fki_try_emulate_msr_gp(regs, err))
			goto handled;
		pr_warn("fki: foreign exception: trap %d err=%#lx rip=%#lx rsp=%#lx\n",
			trapnr, err, rip, regs->sp);
		if (h(0, err | (1UL << 63), regs) == 0)
			goto handled;
		return 0;
	}
	return 0;

handled:
	instruction_pointer_set(kregs, (unsigned long)fki_ret1);
	return 1;
}
NOKPROBE_SYMBOL(fki_fixup_pre);

static int fki_die_pre(struct kprobe *p, struct pt_regs *kregs)
{
	const char *str = (const char *)kregs->di;
	struct pt_regs *regs = (struct pt_regs *)kregs->si;
	unsigned long err = kregs->dx;
	unsigned long rip;
	int i;

	if (!regs || user_mode(regs))
		return 0;
	rip = instruction_pointer(regs);
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		int (*h)(unsigned long, unsigned long, void *) = smp_load_acquire(&fki_fault_slots[i].handler);
		unsigned long lo, hi;

		if (!h)
			continue;
		lo = READ_ONCE(fki_fault_slots[i].lo);
		hi = READ_ONCE(fki_fault_slots[i].hi);
		if (!fki_in_range(rip, lo, hi))
			continue;
		if (fki_try_emulate_msr_gp(regs, err)) {
			instruction_pointer_set(kregs, (unsigned long)fki_early_ret);
			return 1;
		}
		pr_warn("fki: foreign exception: %s err=%#lx rip=%#lx rsp=%#lx cr0=%#lx\n",
			str ? str : "?", err, rip, regs->sp, read_cr0());
		if (h(0, err | (1UL << 63), regs) == 0) {
			instruction_pointer_set(kregs, (unsigned long)fki_early_ret);
			return 1;
		}
	}
	return 0;
}
NOKPROBE_SYMBOL(fki_die_pre);

static int fki_die_addr_pre(struct kprobe *p, struct pt_regs *kregs)
{
	const char *str = (const char *)kregs->di;
	struct pt_regs *regs = (struct pt_regs *)kregs->si;
	unsigned long err = kregs->dx;
	unsigned long gp_addr = kregs->cx;
	unsigned long rip;
	int i;

	if (!regs || user_mode(regs))
		return 0;
	rip = instruction_pointer(regs);
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		int (*h)(unsigned long, unsigned long, void *) = smp_load_acquire(&fki_fault_slots[i].handler);
		unsigned long lo, hi;

		if (!h)
			continue;
		lo = READ_ONCE(fki_fault_slots[i].lo);
		hi = READ_ONCE(fki_fault_slots[i].hi);
		if (!fki_in_range(gp_addr, lo, hi) && !fki_in_range(rip, lo, hi))
			continue;
		if (fki_in_range(rip, lo, hi) && fki_try_emulate_msr_gp(regs, err)) {
			instruction_pointer_set(kregs, (unsigned long)fki_early_ret);
			return 1;
		}
		pr_warn("fki: foreign exception: %s addr=%#lx err=%#lx rip=%#lx rsp=%#lx cr0=%#lx\n",
			str ? str : "?", gp_addr, err, rip, regs->sp, read_cr0());
		if (h(gp_addr, err | (1UL << 63), regs) == 0) {
			instruction_pointer_set(kregs, (unsigned long)fki_early_ret);
			return 1;
		}
	}
	return 0;
}
NOKPROBE_SYMBOL(fki_die_addr_pre);

unsigned long fki_regs_pc(void *regs) { return instruction_pointer((struct pt_regs *)regs); }
EXPORT_SYMBOL(fki_regs_pc);
unsigned long fki_regs_lr(void *regs) { return ((struct pt_regs *)regs)->sp; }
EXPORT_SYMBOL(fki_regs_lr);
unsigned long fki_regs_pstate(void *regs) { return ((struct pt_regs *)regs)->flags; }
EXPORT_SYMBOL(fki_regs_pstate);
void fki_regs_set_pc(void *regs, unsigned long pc) { instruction_pointer_set((struct pt_regs *)regs, pc); }
EXPORT_SYMBOL(fki_regs_set_pc);
void fki_regs_set_sp(void *regs, unsigned long sp) { ((struct pt_regs *)regs)->sp = sp; }
EXPORT_SYMBOL(fki_regs_set_sp);

void fki_regs_set_reg(void *regs, unsigned int n, unsigned long v)
{
	struct pt_regs *r = regs;

	switch (n) {
	case FKI_X86_RAX: r->ax = v; break;
	case FKI_X86_RBX: r->bx = v; break;
	case FKI_X86_RCX: r->cx = v; break;
	case FKI_X86_RDX: r->dx = v; break;
	case FKI_X86_RSI: r->si = v; break;
	case FKI_X86_RDI: r->di = v; break;
	case FKI_X86_RBP: r->bp = v; break;
	case FKI_X86_RSP: r->sp = v; break;
	case FKI_X86_R8:  r->r8 = v; break;
	case FKI_X86_R9:  r->r9 = v; break;
	case FKI_X86_R10: r->r10 = v; break;
	case FKI_X86_R11: r->r11 = v; break;
	case FKI_X86_R12: r->r12 = v; break;
	case FKI_X86_R13: r->r13 = v; break;
	case FKI_X86_R14: r->r14 = v; break;
	case FKI_X86_R15: r->r15 = v; break;
	default: break;
	}
}
EXPORT_SYMBOL(fki_regs_set_reg);

unsigned long fki_regs_reg(void *regs, unsigned int n)
{
	struct pt_regs *r = regs;

	switch (n) {
	case FKI_X86_RAX: return r->ax;
	case FKI_X86_RBX: return r->bx;
	case FKI_X86_RCX: return r->cx;
	case FKI_X86_RDX: return r->dx;
	case FKI_X86_RSI: return r->si;
	case FKI_X86_RDI: return r->di;
	case FKI_X86_RBP: return r->bp;
	case FKI_X86_RSP: return r->sp;
	case FKI_X86_R8:  return r->r8;
	case FKI_X86_R9:  return r->r9;
	case FKI_X86_R10: return r->r10;
	case FKI_X86_R11: return r->r11;
	case FKI_X86_R12: return r->r12;
	case FKI_X86_R13: return r->r13;
	case FKI_X86_R14: return r->r14;
	case FKI_X86_R15: return r->r15;
	default: return 0;
	}
}
EXPORT_SYMBOL(fki_regs_reg);

static int fki_spur_pre(struct kprobe *p, struct pt_regs *kregs)
{
	unsigned long error_code = kregs->di;
	u64 *ptep = (u64 *)kregs->si;
	unsigned long cr2;
	int i;

	/*
	 * On CET/SHSTK CPUs (e.g. AMD Zen 4, X86_FEATURE_SHSTK), Linux 6.12's
	 * spurious_kernel_fault_check() treats any (RW=0, Dirty=1) PTE as a
	 * shadow-stack page and returns 1 ("spurious"), causing an infinite
	 * #PF loop whenever XNU or NT takes a write-protect/CoW fault on a
	 * dirty read-only kernel page! Force return 0 for foreign fault ranges
	 * so the fault reaches page_fault_oops -> foreign fault handler.
	 */
	if (!(error_code & 2UL) || !ptep)
		return 0;
	if ((*ptep) & _PAGE_RW)
		return 0;
	cr2 = read_cr2();
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		unsigned long lo, hi;

		if (!smp_load_acquire(&fki_fault_slots[i].handler))
			continue;
		lo = READ_ONCE(fki_fault_slots[i].lo);
		hi = READ_ONCE(fki_fault_slots[i].hi);
		if (fki_in_range(cr2, lo, hi)) {
			kregs->ax = 0;
			instruction_pointer_set(kregs, (unsigned long)fki_early_ret);
			return 1;
		}
	}
	return 0;
}
NOKPROBE_SYMBOL(fki_spur_pre);

static struct kprobe fki_pf_kp = { .symbol_name = "page_fault_oops", .pre_handler = fki_pf_pre };
static struct kprobe fki_die_kp = { .symbol_name = "die", .pre_handler = fki_die_pre };
static struct kprobe fki_die_addr_kp = { .symbol_name = "die_addr", .pre_handler = fki_die_addr_pre };
static struct kprobe fki_spur_kp = { .symbol_name = "spurious_kernel_fault_check", .pre_handler = fki_spur_pre };
static struct kprobe fki_fixup_kp = { .symbol_name = "fixup_exception", .pre_handler = fki_fixup_pre };
static int fki_probes_installed, fki_die_registered, fki_die_addr_registered, fki_spur_registered;
static int fki_fixup_registered;

static int fki_fault_probes_enable_locked(void)
{
	int err;

	if (fki_probes_installed)
		return 0;
	memset(&fki_pf_kp, 0, sizeof(fki_pf_kp));
	fki_pf_kp.symbol_name = "page_fault_oops";
	fki_pf_kp.pre_handler = fki_pf_pre;
	err = register_kprobe(&fki_pf_kp);
	if (err)
		return err;
	fki_probes_installed = 1;

	memset(&fki_die_kp, 0, sizeof(fki_die_kp));
	fki_die_kp.symbol_name = "die";
	fki_die_kp.pre_handler = fki_die_pre;
	fki_die_registered = register_kprobe(&fki_die_kp) == 0;
	if (!fki_die_registered)
		pr_warn("fki: no die() probe: foreign non-abort exceptions oops\n");

	memset(&fki_die_addr_kp, 0, sizeof(fki_die_addr_kp));
	fki_die_addr_kp.symbol_name = "die_addr";
	fki_die_addr_kp.pre_handler = fki_die_addr_pre;
	fki_die_addr_registered = register_kprobe(&fki_die_addr_kp) == 0;

	memset(&fki_spur_kp, 0, sizeof(fki_spur_kp));
	fki_spur_kp.symbol_name = "spurious_kernel_fault_check";
	fki_spur_kp.pre_handler = fki_spur_pre;
	fki_spur_registered = register_kprobe(&fki_spur_kp) == 0;

	memset(&fki_fixup_kp, 0, sizeof(fki_fixup_kp));
	fki_fixup_kp.symbol_name = "fixup_exception";
	fki_fixup_kp.pre_handler = fki_fixup_pre;
	fki_fixup_registered = register_kprobe(&fki_fixup_kp) == 0;
	if (!fki_fixup_registered)
		pr_warn("fki: no fixup_exception() probe: foreign traps fall back to die()\n");
	return 0;
}

static void fki_fault_probes_disable_locked(void)
{
	if (!fki_probes_installed)
		return;
	unregister_kprobe(&fki_pf_kp);
	if (fki_die_registered) {
		unregister_kprobe(&fki_die_kp);
		fki_die_registered = 0;
	}
	if (fki_die_addr_registered) {
		unregister_kprobe(&fki_die_addr_kp);
		fki_die_addr_registered = 0;
	}
	if (fki_spur_registered) {
		unregister_kprobe(&fki_spur_kp);
		fki_spur_registered = 0;
	}
	if (fki_fixup_registered) {
		unregister_kprobe(&fki_fixup_kp);
		fki_fixup_registered = 0;
	}
	fki_probes_installed = 0;
}

int fki_arch_fault_register(struct fki_domain *dom, unsigned long lo, unsigned long hi,
			    int (*handler)(unsigned long far, unsigned long esr, void *regs))
{
	int i, free_idx = -1, err = 0;

	if (!handler || lo >= hi)
		return -EINVAL;

	mutex_lock(&fki_fault_lock);
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		if (!fki_fault_slots[i].handler) {
			if (free_idx < 0)
				free_idx = i;
			continue;
		}
		/* Reject overlapping ranges or double-registration on the same domain */
		if ((lo < fki_fault_slots[i].hi && fki_fault_slots[i].lo < hi) ||
		    (dom && fki_fault_slots[i].dom == dom)) {
			err = -EBUSY;
			goto out;
		}
	}
	if (free_idx < 0) {
		err = -ENOSPC;
		goto out;
	}

	WRITE_ONCE(fki_fault_slots[free_idx].lo, lo);
	WRITE_ONCE(fki_fault_slots[free_idx].hi, hi);
	fki_fault_slots[free_idx].dom = dom;
	smp_store_release(&fki_fault_slots[free_idx].handler, handler);

	if (fki_fault_active == 0) {
		err = fki_fault_probes_enable_locked();
		if (err) {
			WRITE_ONCE(fki_fault_slots[free_idx].handler, NULL);
			fki_fault_slots[free_idx].dom = NULL;
			goto out;
		}
	}
	fki_fault_active++;
out:
	mutex_unlock(&fki_fault_lock);
	return err;
}

void fki_arch_fault_unregister(struct fki_domain *dom)
{
	int i, removed = 0;

	mutex_lock(&fki_fault_lock);
	for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
		if (fki_fault_slots[i].handler && fki_fault_slots[i].dom == dom) {
			WRITE_ONCE(fki_fault_slots[i].handler, NULL);
			fki_fault_slots[i].dom = NULL;
			fki_fault_active--;
			removed++;
		}
	}
	if (removed) {
		if (fki_fault_active == 0)
			fki_fault_probes_disable_locked();
		else
			synchronize_rcu();
		for (i = 0; i < FKI_MAX_FAULT_SLOTS; i++) {
			if (!fki_fault_slots[i].handler) {
				fki_fault_slots[i].lo = 0;
				fki_fault_slots[i].hi = 0;
			}
		}
	}
	mutex_unlock(&fki_fault_lock);
}

fki_u64 fki_phys_peek(fki_u64 pa)
{
	if (!pfn_valid(PHYS_PFN(pa)))
		return ~0ULL;
	return READ_ONCE(*(u64 *)phys_to_virt(pa & ~7ULL));
}
EXPORT_SYMBOL(fki_phys_peek);

/* ---- multi-domain contiguous memory allocator ---- */

#define FKI_POOL_MAX_CHUNKS 8192	/* 8192 * 2 MiB = 16 GiB max per pool */

static unsigned long carve_base, carve_mb, reserve_mb;
module_param(carve_base, ulong, 0444);
module_param(carve_mb, ulong, 0444);
module_param(reserve_mb, ulong, 0444);

static DEFINE_MUTEX(contig_pool_lock);
static struct page *resv_pg;
static unsigned long resv_cnt;
static unsigned long resv_chunks;
static DECLARE_BITMAP(resv_bmap, FKI_POOL_MAX_CHUNKS);

static struct dev_pagemap carve_pgmap;
static void *carve_va;
static unsigned long carve_chunks;
static DECLARE_BITMAP(carve_bmap, FKI_POOL_MAX_CHUNKS);
static DEFINE_SPINLOCK(carve_lock);
static DECLARE_BITMAP(carve_live_bmap, FKI_POOL_MAX_CHUNKS);

static void fki_reserve(void)
{
	unsigned long cnt = ALIGN(reserve_mb << 20, SZ_2M) >> PAGE_SHIFT;

	if (carve_mb)
		pr_info("fki: %lu MiB at %#lx for the foreign kernel's DRAM (outside the host's memory)\n", carve_mb, carve_base);
	if (!reserve_mb || fki_resolve() || !p_cma_area || !*p_cma_area || !p_cma_alloc)
		return;
	resv_pg = p_cma_alloc(*p_cma_area, cnt, get_order(SZ_2M), true);
	if (resv_pg) {
		resv_cnt = cnt;
		resv_chunks = min_t(unsigned long, (cnt << PAGE_SHIFT) >> 21, FKI_POOL_MAX_CHUNKS);
	}
	pr_info("fki: %lu MiB for the foreign kernel's DRAM %s\n", reserve_mb, resv_pg ? "reserved" : "NOT reserved (CMA)");
}

static int fki_carve_check(unsigned long base, unsigned long len)
{
	unsigned long end = base + len;

	if (end < base) {
		pr_err("fki: carve-out [%#lx, %#lx) overflows physical address space\n", base, end);
		return -EINVAL;
	}
	if (p_efi_mem_type && p_efi_mem_type(base) != -ENOTSUPP) {
		unsigned long a;

		for (a = base; a < end; a += SZ_2M) {
			int t = p_efi_mem_type(a);

			if (t != EFI_LOADER_CODE && t != EFI_LOADER_DATA && t != EFI_BOOT_SERVICES_CODE &&
			    t != EFI_BOOT_SERVICES_DATA && t != EFI_CONVENTIONAL_MEMORY) {
				pr_err("fki: carve-out [%#lx, %#lx) is not all RAM (EFI type %d at %#lx); refusing to map\n",
				       base, end, t, a);
				return -EINVAL;
			}
		}
	}
	if (p_stext && p_end) {
		unsigned long k_start = p_stext - __START_KERNEL_map + phys_base;
		unsigned long k_end = p_end - __START_KERNEL_map + phys_base;

		if (base < k_end && k_start < end) {
			pr_err("fki: carve-out [%#lx, %#lx) overlaps Linux kernel image [%#lx, %#lx); refusing to map\n",
			       base, end, k_start, k_end);
			return -EBUSY;
		}
	}
	if (region_intersects(base, len, IORESOURCE_SYSTEM_RAM, IORES_DESC_NONE) != REGION_DISJOINT) {
		pr_err("fki: carve-out [%#lx, %#lx) overlaps IORESOURCE_SYSTEM_RAM; refusing to map\n",
		       base, end);
		return -EBUSY;
	}
	if (region_intersects(base, len, IORESOURCE_MEM, IORES_DESC_NONE) != REGION_DISJOINT) {
		pr_err("fki: carve-out [%#lx, %#lx) overlaps busy/reserved IORESOURCE_MEM; refusing to map\n",
		       base, end);
		return -EBUSY;
	}
	return 0;
}

struct page *fki_foreign_page(unsigned long pa)
{
	struct page *pg = NULL;

	spin_lock(&carve_lock);
	if (!(pa & ~PAGE_MASK) && carve_va && pa >= carve_base) {
		unsigned long idx = (pa - carve_base) >> 21;

		if (idx < carve_chunks && test_bit(idx, carve_live_bmap)) {
			pg = pfn_to_page(PHYS_PFN(pa));
			get_page(pg);
		}
	}
	spin_unlock(&carve_lock);
	return pg;
}

int fki_foreign_held(unsigned long pa)
{
	int held = -EFAULT;

	spin_lock(&carve_lock);
	if (!(pa & ~PAGE_MASK) && carve_va && pa >= carve_base) {
		unsigned long idx = (pa - carve_base) >> 21;

		if (idx < carve_chunks && test_bit(idx, carve_live_bmap))
			held = page_count(pfn_to_page(PHYS_PFN(pa))) > 1;
	}
	spin_unlock(&carve_lock);
	return held;
}

static bool fki_carve_held(void)
{
	unsigned long pfn;

	for (pfn = PHYS_PFN(carve_pgmap.range.start); pfn <= PHYS_PFN(carve_pgmap.range.end); pfn++)
		if (page_count(pfn_to_page(pfn)) > 1)
			return true;
	return false;
}

static void *fki_carve_map_locked(void)
{
	void *va;
	unsigned long len;

	if (carve_va)
		return carve_va;
	len = ALIGN_DOWN(carve_mb << 20, SZ_2M);
	if (!len || fki_carve_check(carve_base, len))
		return NULL;
	carve_pgmap.type = MEMORY_DEVICE_GENERIC;
	carve_pgmap.range.start = carve_base;
	carve_pgmap.range.end = carve_base + len - 1;
	carve_pgmap.nr_range = 1;
	va = memremap_pages(&carve_pgmap, numa_node_id());
	if (IS_ERR(va)) {
		pr_warn("fki: no pages for the carve-out at %#lx (%ld)\n", carve_base, PTR_ERR(va));
		return NULL;
	}
	carve_va = va;
	carve_chunks = min_t(unsigned long, len >> 21, FKI_POOL_MAX_CHUNKS);
	return va;
}

int fki_contig_alloc(unsigned long size, struct fki_region *r)
{
	unsigned long n = 1;
	struct page *pg;
	int err = fki_resolve();

	if (err)
		return err;

	/* 1. Try multi-domain carve-out pool (2 MiB chunks) */
	if (size >= SZ_2M && carve_mb && ALIGN(size, SZ_2M) <= (carve_mb << 20) && !(carve_base & (SZ_2M - 1))) {
		unsigned long clen = ALIGN(size, SZ_2M);
		unsigned long need = clen >> 21;
		unsigned long pos;
		void *va;

		mutex_lock(&contig_pool_lock);
		if (!carve_va) {
			err = fki_carve_check(carve_base, clen);
			if (err) {
				mutex_unlock(&contig_pool_lock);
				return err;
			}
		}
		va = fki_carve_map_locked();
		if (va && need <= carve_chunks) {
			pos = bitmap_find_next_zero_area(carve_bmap, carve_chunks, 0, need, 0);
			if (pos < carve_chunks) {
				bitmap_set(carve_bmap, pos, need);
				spin_lock(&carve_lock);
				bitmap_set(carve_live_bmap, pos, need);
				spin_unlock(&carve_lock);
				mutex_unlock(&contig_pool_lock);
				r->va = (char *)va + (pos << 21);
				r->pa = carve_base + (pos << 21);
				r->size = clen;
				memset(r->va, 0, r->size);
				r->handle = (void *)(4UL | (pos << 8));
				return 0;
			}
		} else if (!va) {
			pr_warn("fki: carve-out at %#lx not mappable\n", carve_base);
		}
		mutex_unlock(&contig_pool_lock);
	}

	/* 2. Try multi-domain reserved CMA pool (2 MiB chunks) */
	if (size >= SZ_2M && resv_pg && resv_chunks) {
		unsigned long clen = ALIGN(size, SZ_2M);
		unsigned long need = clen >> 21;
		unsigned long pos;

		mutex_lock(&contig_pool_lock);
		if (need <= resv_chunks) {
			pos = bitmap_find_next_zero_area(resv_bmap, resv_chunks, 0, need, 0);
			if (pos < resv_chunks) {
				bitmap_set(resv_bmap, pos, need);
				mutex_unlock(&contig_pool_lock);
				r->va = (char *)page_address(resv_pg) + (pos << 21);
				r->pa = page_to_phys(resv_pg) + (pos << 21);
				r->size = clen;
				memset(r->va, 0, r->size);
				r->handle = (void *)(2UL | (pos << 8));
				return 0;
			}
		}
		mutex_unlock(&contig_pool_lock);
	}

	/* 3. Dynamic CMA allocation (supports multiple concurrent domains) */
	if (size >= (16UL << 20) && p_cma_area && *p_cma_area && p_cma_alloc && p_cma_release) {
		unsigned long cnt = ALIGN(size, SZ_2M) >> PAGE_SHIFT;
		pg = p_cma_alloc(*p_cma_area, cnt, get_order(SZ_2M), true);
		if (pg) {
			r->va = page_address(pg);
			memset(r->va, 0, cnt << PAGE_SHIFT);
			r->pa = page_to_phys(pg);
			r->size = cnt << PAGE_SHIFT;
			r->handle = (void *)((unsigned long)pg | 1);
			return 0;
		}
	}

	/* 4. Fallback to alloc_contig_pages (power-of-two pages) */
	if (!p_alloc_contig)
		return -ENOENT;
	while ((n << PAGE_SHIFT) < size)
		n <<= 1;
	pg = p_alloc_contig(n, GFP_KERNEL | __GFP_NOWARN, numa_node_id(), NULL);
	if (!pg)
		return -ENOMEM;
	r->va = page_address(pg);
	memset(r->va, 0, n << PAGE_SHIFT);
	r->pa = page_to_phys(pg);
	r->size = n << PAGE_SHIFT;
	r->handle = pg;
	return 0;
}
EXPORT_SYMBOL(fki_contig_alloc);

void fki_contig_free(struct fki_region *r)
{
	unsigned long h = (unsigned long)r->handle;

	if (h & 4UL) {
		unsigned long pos = h >> 8;
		unsigned long cnt = r->size >> 21;

		mutex_lock(&contig_pool_lock);
		spin_lock(&carve_lock);
		bitmap_clear(carve_live_bmap, pos, cnt);
		spin_unlock(&carve_lock);
		bitmap_clear(carve_bmap, pos, cnt);
		mutex_unlock(&contig_pool_lock);
		return;
	}
	if (h & 2UL) {
		unsigned long pos = h >> 8;
		unsigned long cnt = r->size >> 21;

		mutex_lock(&contig_pool_lock);
		bitmap_clear(resv_bmap, pos, cnt);
		mutex_unlock(&contig_pool_lock);
		return;
	}
	if (h & 1UL) {
		p_cma_release(*p_cma_area, (struct page *)(h & ~1UL), r->size >> PAGE_SHIFT);
		return;
	}
	if (p_free_contig && r->handle)
		p_free_contig(page_to_pfn((struct page *)r->handle), r->size >> PAGE_SHIFT);
}
EXPORT_SYMBOL(fki_contig_free);

/* ---- Dynamic shared RAM pool (buddy allocator, zero CMA) & Linux shrinker ---- */

static unsigned int host_reserve_mb;
module_param(host_reserve_mb, uint, 0644);
MODULE_PARM_DESC(host_reserve_mb, "Host Linux RAM reserve in MiB (0 = auto)");

static atomic64_t fki_dyn_bytes_live = ATOMIC64_INIT(0);

static int fki_dyn_mb_get(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%lld\n", atomic64_read(&fki_dyn_bytes_live) >> 20);
}

static const struct kernel_param_ops fki_dyn_mb_ops = {
	.get = fki_dyn_mb_get,
};
module_param_cb(dyn_mb, &fki_dyn_mb_ops, NULL, 0444);
MODULE_PARM_DESC(dyn_mb, "Total dynamic shared RAM currently allocated to guest kernels (MiB)");

fki_u64 fki_host_mem_total_bytes(void)
{
	return (fki_u64)totalram_pages() << PAGE_SHIFT;
}
EXPORT_SYMBOL(fki_host_mem_total_bytes);

fki_u64 fki_host_mem_avail_bytes(void)
{
	return (fki_u64)si_mem_available() << PAGE_SHIFT;
}
EXPORT_SYMBOL(fki_host_mem_avail_bytes);

fki_u64 fki_dyn_mem_bytes(void)
{
	s64 v = atomic64_read(&fki_dyn_bytes_live);
	return v > 0 ? (fki_u64)v : 0;
}
EXPORT_SYMBOL(fki_dyn_mem_bytes);

static u64 fki_host_reserve_bytes(void)
{
	u64 total, auto_res;

	if (host_reserve_mb > 0)
		return (u64)host_reserve_mb << 20;
	total = fki_host_mem_total_bytes();
	auto_res = total / 12ULL;
	if (auto_res < (128ULL << 20))
		auto_res = 128ULL << 20;
	if (auto_res > (1024ULL << 20))
		auto_res = 1024ULL << 20;
	return auto_res;
}

static atomic_t fki_in_alloc = ATOMIC_INIT(0);

struct fki_chunk_alloc_ctx {
	unsigned int order;
	struct fki_region *r;
	bool is_meta;
	int err;
};

static void fki_chunk_alloc_sleepable(void *p)
{
	struct fki_chunk_alloc_ctx *c = p;
	u64 bytes = (u64)PAGE_SIZE << c->order;
	u64 avail = fki_host_mem_avail_bytes();
	u64 reserve = c->is_meta ? (32ULL << 20) : fki_host_reserve_bytes();
	struct page *pg;
	gfp_t gfp = GFP_KERNEL | __GFP_ZERO | __GFP_NOWARN | __GFP_NORETRY;

	if (!c->r || c->order > 10) {
		c->err = -EINVAL;
		return;
	}
	if (avail < reserve + bytes) {
		c->err = -ENOMEM;
		return;
	}

	atomic_inc(&fki_in_alloc);
	/* A free 2 MiB block first, without waking kswapd or compacting */
	pg = alloc_pages(gfp & ~(__GFP_RECLAIM | __GFP_NORETRY), c->order);
	if (!pg)
		pg = alloc_pages(gfp, c->order);
	if (!pg && c->order > 0) {
		/* Allow brief compaction for 2 MiB chunks if host has ample free RAM */
		if (avail >= reserve + (bytes * 4ULL))
			pg = alloc_pages(GFP_KERNEL | __GFP_ZERO | __GFP_NOWARN | __GFP_RETRY_MAYFAIL, c->order);
	}
	atomic_dec(&fki_in_alloc);
	if (!pg) {
		c->err = -ENOMEM;
		return;
	}

	c->r->va = page_address(pg);
	c->r->pa = page_to_phys(pg);
	c->r->size = bytes;
	c->r->handle = pg;
	atomic64_add((s64)bytes, &fki_dyn_bytes_live);
	c->err = 0;
}

static int fki_chunk_alloc_common(unsigned int order, struct fki_region *r, bool is_meta)
{
	struct fki_chunk_alloc_ctx ctx = { order, r, is_meta, -ENOMEM };
	fki_sleepable_run(fki_chunk_alloc_sleepable, &ctx);
	return ctx.err;
}

int fki_chunk_alloc(unsigned int order, struct fki_region *r)
{
	return fki_chunk_alloc_common(order, r, false);
}
EXPORT_SYMBOL(fki_chunk_alloc);

int fki_chunk_alloc_meta(unsigned int order, struct fki_region *r)
{
	return fki_chunk_alloc_common(order, r, true);
}
EXPORT_SYMBOL(fki_chunk_alloc_meta);

void fki_chunk_free(struct fki_region *r)
{
	unsigned int order;

	if (!r || !r->handle || !r->size)
		return;
	order = get_order(r->size);
	__free_pages((struct page *)r->handle, order);
	atomic64_sub((s64)r->size, &fki_dyn_bytes_live);
	r->va = NULL;
	r->pa = 0;
	r->size = 0;
	r->handle = NULL;
}
EXPORT_SYMBOL(fki_chunk_free);

struct fki_shrink_wrap {
	struct shrinker *s;
	fki_shrink_cb_t cb;
	void *ctx;
};

static unsigned long fki_shrink_count(struct shrinker *s, struct shrink_control *sc)
{
	struct fki_shrink_wrap *w = s->private_data;
	if (atomic_read(&fki_in_alloc) > 0)
		return 0;
	return w && w->cb ? w->cb(w->ctx, 0, 0) : 0;
}

static unsigned long fki_shrink_scan(struct shrinker *s, struct shrink_control *sc)
{
	struct fki_shrink_wrap *w = s->private_data;
	if (!w || !w->cb || atomic_read(&fki_in_alloc) > 0)
		return SHRINK_STOP;
	return w->cb(w->ctx, sc->nr_to_scan, 1);
}

void *fki_shrinker_add(const char *name, fki_shrink_cb_t cb, void *ctx)
{
	struct fki_shrink_wrap *w;

	if (!name || !cb)
		return NULL;
	w = kzalloc(sizeof(*w), GFP_KERNEL);
	if (!w)
		return NULL;
	w->cb = cb;
	w->ctx = ctx;
	w->s = shrinker_alloc(0, "fki-%s", name);
	if (!w->s) {
		kfree(w);
		return NULL;
	}
	w->s->count_objects = fki_shrink_count;
	w->s->scan_objects = fki_shrink_scan;
	w->s->seeks = DEFAULT_SEEKS;
	w->s->batch = 1;
	w->s->private_data = w;
	shrinker_register(w->s);
	return w;
}
EXPORT_SYMBOL(fki_shrinker_add);

void fki_shrinker_del(void *handle)
{
	struct fki_shrink_wrap *w = handle;

	if (!w)
		return;
	if (w->s)
		shrinker_free(w->s);
	kfree(w);
}
EXPORT_SYMBOL(fki_shrinker_del);

int fki_chunk_split_alloc(unsigned int order, struct fki_region *r, int is_meta)
{
	int err = fki_chunk_alloc_common(order, r, is_meta != 0);
	if (err)
		return err;
	if (order > 0)
		split_page((struct page *)r->handle, order);
	return 0;
}
EXPORT_SYMBOL(fki_chunk_split_alloc);

void fki_split_page_free(fki_u64 pa)
{
	if (!pa)
		return;
	__free_page(pfn_to_page(pa >> PAGE_SHIFT));
	atomic64_sub((s64)PAGE_SIZE, &fki_dyn_bytes_live);
}
EXPORT_SYMBOL(fki_split_page_free);

void *fki_phys_to_virt(fki_u64 pa)
{
	return phys_to_virt(pa);
}
EXPORT_SYMBOL(fki_phys_to_virt);

void *fki_kvzalloc(unsigned long size)
{
	return kvzalloc(size, GFP_KERNEL);
}
EXPORT_SYMBOL(fki_kvzalloc);

void fki_kvfree(void *ptr)
{
	kvfree(ptr);
}
EXPORT_SYMBOL(fki_kvfree);

/* ---- multi-domain top foreign windows (PML4 -> PDPT) ---- */

static DEFINE_MUTEX(fki_window_lock);
static DEFINE_SPINLOCK(fki_ext_pml4_lock);
static struct page *fki_alloc_pdpt[256];	/* PML4 slots 256..511 allocated by fki */
static bool fki_ext_pml4[256];			/* PML4 slots 256..511 installed externally */

static void fki_tlb_flush_local(void)
{
	unsigned long cr4 = __read_cr4();

	if (cr4 & X86_CR4_PGE) {
		__write_cr4(cr4 & ~X86_CR4_PGE);
		__write_cr4(cr4);
	} else {
		write_cr3(__read_cr3());
	}
}

static void fki_tlb_flush_ipi(void *unused)
{
	(void)unused;
	fki_tlb_flush_local();
}

static void fki_tlb_flush_sleepable(void *unused)
{
	(void)unused;
	if (!irqs_disabled() && !in_atomic()) {
		if (p_flush_tlb_all)
			p_flush_tlb_all();
		else
			on_each_cpu(fki_tlb_flush_ipi, NULL, 1);
	} else {
		fki_tlb_flush_local();
	}
}

static void fki_tlb_flush(void)
{
	fki_sleepable_run(fki_tlb_flush_sleepable, NULL);
}

/*
 * Return the L1 (1 GiB / PDPT / PUD) table backing the 512 GiB PML4 slot containing va.
 * - For XNU (PML4[511], 0xffffff8000000000+): returns Linux's existing level3_kernel_pgt.
 * - For Windows NT (PML4[496..509], 0xfffff80000000000+): allocates a fresh PDPT page,
 *   installs it into init_top_pgt[slot], and synchronizes all process PGDs globally.
 */
int fki_window_l1(unsigned long va, unsigned long long **l1_va, fki_u64 *l1_pa)
{
	u64 cr3_pa = __read_cr3() & PAGE_MASK & ~BIT_ULL(63);
	u64 *cur_top = phys_to_virt(cr3_pa);
	unsigned int slot;
	u64 e;

	if (fki_resolve())
		return -ENOENT;

	if (pgtable_l5_enabled()) {
		e = READ_ONCE(cur_top[(va >> 48) & 511]);
		if (!(e & _PAGE_PRESENT) || (e & _PAGE_PSE))
			return -ENOENT;
		cur_top = phys_to_virt(e & PTE_PFN_MASK);
	}

	slot = (va >> 39) & 511;
	e = READ_ONCE(cur_top[slot]);
	if ((e & _PAGE_PRESENT) && !(e & _PAGE_PSE)) {
		*l1_pa = e & PTE_PFN_MASK;
		*l1_va = phys_to_virt(*l1_pa);
		return 0;
	}

	/* Auto-populate empty upper-half PML4 slots (4-level paging) */
	if (pgtable_l5_enabled() || slot < 256 || !p_init_top_pgt)
		return -ENOENT;
	if (in_atomic() || irqs_disabled())
		return -EAGAIN;

	mutex_lock(&fki_window_lock);
	e = READ_ONCE(p_init_top_pgt[slot]);
	if (!(e & _PAGE_PRESENT)) {
		struct page *pg = alloc_page(GFP_KERNEL | __GFP_ZERO);
		u64 pa, desc;

		if (!pg) {
			mutex_unlock(&fki_window_lock);
			return -ENOMEM;
		}
		pa = page_to_phys(pg);
		desc = (pa & PTE_PFN_MASK) | _KERNPG_TABLE;
		fki_alloc_pdpt[slot - 256] = pg;
		WRITE_ONCE(p_init_top_pgt[slot], desc);
		smp_mb();
		e = desc;
		pr_info("fki: installed new PDPT for PML4[%u] at pa=%#llx\n", slot, pa);
	} else if (e & _PAGE_PSE) {
		mutex_unlock(&fki_window_lock);
		return -ENOENT;
	}

	/* Synchronize PML4[slot] into all existing process PGDs and current CR3 */
	{
		unsigned long slot_base = 0xffff000000000000UL | ((unsigned long)slot << 39);

		if (p_arch_sync_kernel_mappings)
			p_arch_sync_kernel_mappings(slot_base, slot_base);
		if (!(READ_ONCE(cur_top[slot]) & _PAGE_PRESENT))
			WRITE_ONCE(cur_top[slot], e);
		smp_mb();
		fki_tlb_flush();
	}
	mutex_unlock(&fki_window_lock);

	*l1_pa = e & PTE_PFN_MASK;
	*l1_va = phys_to_virt(*l1_pa);
	return 0;
}
EXPORT_SYMBOL(fki_window_l1);

static void fki_window_cleanup(void)
{
	int i;
	bool cleared = false;
	u64 *cur_top;
	unsigned long flags;

	if (pgtable_l5_enabled())
		return;
	mutex_lock(&fki_window_lock);
	cur_top = phys_to_virt(__read_cr3() & PAGE_MASK & ~BIT_ULL(63));
	for (i = 0; i < 256; i++) {
		unsigned int slot = 256 + i;
		struct page *pg = fki_alloc_pdpt[i];
		struct page *pgd_page;
		bool ext;

		spin_lock_irqsave(&fki_ext_pml4_lock, flags);
		ext = fki_ext_pml4[i];
		fki_ext_pml4[i] = false;
		spin_unlock_irqrestore(&fki_ext_pml4_lock, flags);

		if (!pg && !ext)
			continue;
		if (pg)
			memset(page_address(pg), 0, PAGE_SIZE);
		if (p_init_top_pgt)
			WRITE_ONCE(p_init_top_pgt[slot], 0);
		if (p_pgd_lock && p_pgd_list) {
			spin_lock_irqsave(p_pgd_lock, flags);
			list_for_each_entry(pgd_page, p_pgd_list, lru) {
				u64 *pgd = (u64 *)page_address(pgd_page);
				WRITE_ONCE(pgd[slot], 0);
			}
			spin_unlock_irqrestore(p_pgd_lock, flags);
		}
		WRITE_ONCE(cur_top[slot], 0);
		cleared = true;
	}
	if (cleared) {
		smp_mb();
		fki_tlb_flush();
		for (i = 0; i < 256; i++) {
			if (fki_alloc_pdpt[i]) {
				__free_page(fki_alloc_pdpt[i]);
				fki_alloc_pdpt[i] = NULL;
			}
		}
	}
	mutex_unlock(&fki_window_lock);
}

int fki_pml4_set(unsigned int slot, fki_u64 desc)
{
	u64 *cur_top;
	unsigned long flags, pgd_flags;
	struct page *pgd_page;

	if (pgtable_l5_enabled() || slot < 256 || slot >= 511)
		return -EINVAL;
	if (fki_resolve() || !p_init_top_pgt)
		return -ENOENT;

	spin_lock_irqsave(&fki_ext_pml4_lock, flags);
	if (fki_alloc_pdpt[slot - 256]) {
		spin_unlock_irqrestore(&fki_ext_pml4_lock, flags);
		return -EBUSY;
	}
	if (desc != 0) {
		u64 cur = READ_ONCE(p_init_top_pgt[slot]);
		if ((cur & _PAGE_PRESENT) && !fki_ext_pml4[slot - 256]) {
			spin_unlock_irqrestore(&fki_ext_pml4_lock, flags);
			pr_err("fki: fki_pml4_set slot %u busy (cur=%#llx)\n", slot, cur);
			return -EBUSY;
		}
		fki_ext_pml4[slot - 256] = true;
	} else {
		if (!fki_ext_pml4[slot - 256]) {
			spin_unlock_irqrestore(&fki_ext_pml4_lock, flags);
			return 0;
		}
		fki_ext_pml4[slot - 256] = false;
	}

	WRITE_ONCE(p_init_top_pgt[slot], desc);
	if (p_pgd_lock && p_pgd_list) {
		spin_lock_irqsave(p_pgd_lock, pgd_flags);
		list_for_each_entry(pgd_page, p_pgd_list, lru) {
			u64 *pgd = (u64 *)page_address(pgd_page);
			WRITE_ONCE(pgd[slot], desc);
		}
		spin_unlock_irqrestore(p_pgd_lock, pgd_flags);
	}
	cur_top = phys_to_virt(__read_cr3() & PAGE_MASK & ~BIT_ULL(63));
	WRITE_ONCE(cur_top[slot], desc);
	smp_mb();
	spin_unlock_irqrestore(&fki_ext_pml4_lock, flags);

	fki_tlb_flush();
	return 0;
}
EXPORT_SYMBOL(fki_pml4_set);

void fki_tlb_flush_all(void)
{
	fki_tlb_flush();
}
EXPORT_SYMBOL(fki_tlb_flush_all);

void fki_window_set(unsigned long long *slot, fki_u64 desc)
{
	WRITE_ONCE(*slot, desc);
	smp_mb();
	fki_tlb_flush();
}
EXPORT_SYMBOL(fki_window_set);

/* ---- Linux-compliant alternate stack & RFLAGS preservation ---- */

static void *fki_alt_stack[NR_CPUS];
#define FKI_ALT_STACK_ORDER get_order(4 * THREAD_SIZE)

void fki_arch_linux_runs(void (*fn)(void *), void *arg)
{
	unsigned long flags;
	unsigned long sp = current_stack_pointer;
	unsigned long base = (unsigned long)task_stack_page(current);
	unsigned long alt_base;
	int cpu;

	local_irq_save(flags);
	cpu = smp_processor_id();
	alt_base = (unsigned long)fki_alt_stack[cpu];
	/*
	 * Run directly if already on current's real Linux task stack,
	 * on a Linux IRQ/softirq/NMI stack (in_interrupt()), or already
	 * on fki_alt_stack[cpu] (never re-entrantly overwrite alt stack!).
	 */
	if ((sp >= base && sp < base + THREAD_SIZE) ||
	    in_interrupt() ||
	    (alt_base && sp >= alt_base && sp < alt_base + (4 * THREAD_SIZE))) {
		local_irq_restore(flags);
		fn(arg);
		return;
	}
	fki_run_on_stack(fn, arg, (char *)fki_alt_stack[cpu] + (4 * THREAD_SIZE));
	local_irq_restore(flags);
}

static void fki_read_apicid(void *p)
{
	unsigned int eax, ebx, ecx, edx;

	cpuid(0, &eax, &ebx, &ecx, &edx);
	if (eax >= 0xb) {
		cpuid_count(0xb, 0, &eax, &ebx, &ecx, &edx);
		if (ebx) {
			*(u64 *)p = edx;
			return;
		}
	}
	cpuid(1, &eax, &ebx, &ecx, &edx);
	*(u64 *)p = (ebx >> 24) & 0xff;
}

int fki_arch_cpu_mpidr(int phys_cpu, fki_u64 *mpidr)
{
	u64 v = 0;
	int err;

	err = smp_call_function_single(phys_cpu, fki_read_apicid, &v, 1);
	*mpidr = v;
	return err;
}

/* ---- FKI v5 EL0-host primitives (unsupported on native Ring-0 x86_64) ---- */

int fki_kmem_alloc(unsigned long size, unsigned long high_va, fki_u64 pa_base, struct fki_region *r) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_kmem_alloc);
int fki_kmem_alias(struct fki_region *r, unsigned long va, unsigned long size) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_kmem_alias);
void fki_kmem_free(struct fki_region *r) {}
EXPORT_SYMBOL(fki_kmem_free);
int fki_high_map(unsigned long va, fki_u64 xpa, unsigned long size, int prot) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_high_map);
void fki_high_unmap(unsigned long va, unsigned long size) {}
EXPORT_SYMBOL(fki_high_unmap);
void fki_high_flush(void) {}
EXPORT_SYMBOL(fki_high_flush);
int fki_high_txn_begin(unsigned long va, unsigned long size, void **handle_out)
{
	if (handle_out)
		*handle_out = NULL;
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(fki_high_txn_begin);
void fki_high_txn_restore(void *txn) {}
EXPORT_SYMBOL(fki_high_txn_restore);
void fki_high_txn_end(void *txn) {}
EXPORT_SYMBOL(fki_high_txn_end);

int fki_high_read_u64x2(unsigned long va, fki_u64 *out0, fki_u64 *out1)
{
	fki_u64 pair[2];

	if (!out0 || !out1 || (va & 7UL) || va < 0xffff800000000000UL || va > ~0UL - sizeof(pair))
		return -EFAULT;
	if (copy_from_kernel_nofault(pair, (const void *)va, sizeof(pair)) != 0)
		return -EFAULT;
	*out0 = pair[0];
	*out1 = pair[1];
	return 0;
}
EXPORT_SYMBOL(fki_high_read_u64x2);

void fki_icache_flush(unsigned long va, unsigned long size)
{
	(void)va;
	(void)size;
	sync_core();
}
EXPORT_SYMBOL(fki_icache_flush);

void *fki_as_create(void) { return NULL; }
EXPORT_SYMBOL(fki_as_create);
void fki_as_destroy(void *as) {}
EXPORT_SYMBOL(fki_as_destroy);
int fki_as_map(void *as, unsigned long va, fki_u64 xpa, unsigned long size, int prot) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_as_map);
void fki_as_unmap(void *as, unsigned long va, unsigned long size) {}
EXPORT_SYMBOL(fki_as_unmap);
void fki_as_flush(void *as) {}
EXPORT_SYMBOL(fki_as_flush);

void *fki_utcb_create(void *as) { return NULL; }
EXPORT_SYMBOL(fki_utcb_create);
void fki_utcb_destroy(void *utcb) {}
EXPORT_SYMBOL(fki_utcb_destroy);
int fki_utcb_set_as(void *utcb, void *as) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_set_as);
int fki_utcb_set_pac(void *utcb, const struct fki_pac_keys *keys) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_set_pac);
int fki_utcb_run(void *utcb, struct fki_utcb_regs *regs, struct fki_utcb_stop *stop) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_run);
int fki_utcb_resume(void *utcb, struct fki_utcb_regs *regs, struct fki_utcb_stop *stop) { return -ENOSYS; }
EXPORT_SYMBOL(fki_utcb_resume);
int fki_utcb_sync_regs(void *utcb, struct fki_utcb_regs *regs) { return -ENOSYS; }
EXPORT_SYMBOL(fki_utcb_sync_regs);
int fki_utcb_fpu_read(void *utcb, void *buf, unsigned long len) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_fpu_read);
int fki_utcb_fpu_write(void *utcb, const void *buf, unsigned long len) { return -EOPNOTSUPP; }
EXPORT_SYMBOL(fki_utcb_fpu_write);

/* ---- arch init / exit ---- */

static void fki_free_alt_stacks(void)
{
	int cpu;

	for_each_possible_cpu(cpu) {
		if (fki_alt_stack[cpu])
			free_pages((unsigned long)fki_alt_stack[cpu], FKI_ALT_STACK_ORDER);
		fki_alt_stack[cpu] = NULL;
	}
}

int fki_arch_init(void)
{
	int cpu;

	if (!boot_cpu_has(X86_FEATURE_CONSTANT_TSC)) {
		pr_err("fki: CPU lacks constant_tsc\n");
		return -ENODEV;
	}
	if (!fki_counter_frequency()) {
		pr_err("fki: TSC frequency unknown (tsc_khz=0, cpu_khz=0)\n");
		return -ENODEV;
	}
	for_each_possible_cpu(cpu) {
		struct page *pg = alloc_pages(GFP_KERNEL, FKI_ALT_STACK_ORDER);

		if (!pg) {
			fki_free_alt_stacks();
			return -ENOMEM;
		}
		fki_alt_stack[cpu] = page_address(pg);
	}
	fki_resolve();
	fki_reserve();
	return 0;
}

void fki_arch_exit(void)
{
	fki_window_cleanup();
	if (resv_pg && bitmap_empty(resv_bmap, resv_chunks) && p_cma_release && p_cma_area && *p_cma_area)
		p_cma_release(*p_cma_area, resv_pg, resv_cnt);
	if (carve_va) {
		unsigned int n = 0;

		while (fki_carve_held()) {
			if (n++ % 100 == 0)
				pr_warn("fki: the host still holds pages of the carve-out; waiting for them\n");
			msleep(100);
		}
		memunmap_pages(&carve_pgmap);
	}
	fki_free_alt_stacks();
}
