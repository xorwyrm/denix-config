// SPDX-License-Identifier: GPL-2.0-only
/*
 * Zero-copy linear framebuffer misc device (/dev/fki-<dom>-fb) and
 * low-latency live HID input ring device (/dev/fki-<dom>-input).
 */
#include "fki.h"
#include "fki_internal.h"
#include "../seamless/fki_seamless.h"
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/pci.h>
#include <linux/mm.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

/* ---- Zero-copy framebuffer misc device ---- */

struct fki_fb_dev {
	struct miscdevice misc;
	char devname[32];
	struct fki_fb_info info;
	unsigned long pfn;
};

static long fki_fb_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct fki_fb_dev *fb = container_of(file->private_data, struct fki_fb_dev, misc);

	if (cmd == FKI_FB_GET_INFO) {
		if (copy_to_user((void __user *)arg, &fb->info, sizeof(fb->info)))
			return -EFAULT;
		return 0;
	}
	return -ENOTTY;
}

static int fki_fb_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct fki_fb_dev *fb = container_of(file->private_data, struct fki_fb_dev, misc);
	unsigned long off = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long len = vma->vm_end - vma->vm_start;

	if (off >= fb->info.size || len > fb->info.size - off)
		return -EINVAL;

	vm_flags_set(vma, VM_IO | VM_DONTEXPAND | VM_DONTDUMP);
	return remap_pfn_range(vma, vma->vm_start, fb->pfn + vma->vm_pgoff,
			       len, vma->vm_page_prot);
}

static ssize_t fki_fb_read(struct file *file, char __user *ubuf, size_t len, loff_t *ppos)
{
	struct fki_fb_dev *fb = container_of(file->private_data, struct fki_fb_dev, misc);
	void *kva;

	if (*ppos < 0 || (u64)*ppos >= fb->info.size)
		return 0;
	if (len > fb->info.size - (u64)*ppos)
		len = (size_t)(fb->info.size - (u64)*ppos);
	kva = phys_to_virt((phys_addr_t)fb->info.pa + (phys_addr_t)*ppos);
	if (copy_to_user(ubuf, kva, len))
		return -EFAULT;
	*ppos += len;
	return (ssize_t)len;
}

static const struct file_operations fki_fb_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = fki_fb_ioctl,
	.mmap           = fki_fb_mmap,
	.read           = fki_fb_read,
	.llseek         = default_llseek,
};

int fki_dom_fb_register(struct fki_domain *dom, const char *devname,
			fki_u64 pa, unsigned long bytes,
			unsigned int width, unsigned int height,
			unsigned int stride, unsigned int bpp)
{
	struct fki_fb_dev *fb;
	int err;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !devname || !pa || !bytes)
		return -EINVAL;
	if (dom->fb)
		fki_dom_fb_unregister(dom);

	fb = kzalloc(sizeof(*fb), GFP_KERNEL);
	if (!fb)
		return -ENOMEM;

	strscpy(fb->devname, devname, sizeof(fb->devname));
	fb->info.width = width;
	fb->info.height = height;
	fb->info.stride = stride;
	fb->info.bpp = bpp;
	fb->info.size = PAGE_ALIGN(bytes);
	fb->info.pa = pa;
	fb->pfn = (unsigned long)(pa >> PAGE_SHIFT);

	fb->misc.minor = MISC_DYNAMIC_MINOR;
	fb->misc.name = fb->devname;
	fb->misc.fops = &fki_fb_fops;
	fb->misc.mode = 0666;

	err = misc_register(&fb->misc);
	if (err) {
		kfree(fb);
		return err;
	}
	dom->fb = fb;
	pr_info("fki: registered zero-copy /dev/%s (%ux%u@%ubpp, %llu bytes @ pa 0x%llx)\n",
		fb->devname, width, height, bpp, (unsigned long long)fb->info.size,
		(unsigned long long)pa);
	return 0;
}
EXPORT_SYMBOL(fki_dom_fb_register);

void fki_dom_fb_unregister(struct fki_domain *dom)
{
	struct fki_fb_dev *fb;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->fb)
		return;
	fb = dom->fb;
	dom->fb = NULL;
	misc_deregister(&fb->misc);
	kfree(fb);
}
EXPORT_SYMBOL(fki_dom_fb_unregister);

/* ---- Low-latency live HID input ring device ---- */

#define FKI_INPUT_RING_SZ 16384U /* 2048 x 8-byte fki_input_event */

struct fki_input_dev {
	struct miscdevice misc;
	char devname[32];
	struct fki_domain *dom;
	spinlock_t lock;
	unsigned int head;
	unsigned int tail;
	unsigned char ring[FKI_INPUT_RING_SZ];
};

static ssize_t fki_input_write(struct file *file, const char __user *ubuf,
			       size_t len, loff_t *ppos)
{
	struct fki_input_dev *inp = container_of(file->private_data, struct fki_input_dev, misc);
	unsigned char kbuf[512];
	size_t done = 0;

	(void)ppos;
	/* Only accept multiples of 8-byte fki_input_event */
	len &= ~(size_t)7;
	if (!len)
		return 0;

	while (done < len) {
		size_t chunk = min(len - done, sizeof(kbuf));
		unsigned long flags;
		unsigned int used, space, i;

		if (copy_from_user(kbuf, ubuf + done, chunk))
			return done ? (ssize_t)done : -EFAULT;

		spin_lock_irqsave(&inp->lock, flags);
		used = inp->head - inp->tail;
		space = FKI_INPUT_RING_SZ - used;
		if (chunk > space)
			chunk = space & ~(size_t)7;
		for (i = 0; i < chunk; i++)
			inp->ring[(inp->head + i) & (FKI_INPUT_RING_SZ - 1)] = kbuf[i];
		inp->head += (unsigned int)chunk;
		spin_unlock_irqrestore(&inp->lock, flags);

		if (!chunk)
			break;
		done += chunk;
	}

	if (done && inp->dom)
		fki_dom_kick_cpu(inp->dom, 0);
	return (ssize_t)done;
}

static __poll_t fki_input_poll(struct file *file, poll_table *wait)
{
	(void)file;
	(void)wait;
	return EPOLLOUT | EPOLLWRNORM;
}

static const struct file_operations fki_input_fops = {
	.owner = THIS_MODULE,
	.write = fki_input_write,
	.poll  = fki_input_poll,
};

int fki_dom_input_register(struct fki_domain *dom, const char *devname)
{
	struct fki_input_dev *inp;
	int err;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !devname)
		return -EINVAL;
	if (dom->inp)
		fki_dom_input_unregister(dom);

	inp = kzalloc(sizeof(*inp), GFP_KERNEL);
	if (!inp)
		return -ENOMEM;

	strscpy(inp->devname, devname, sizeof(inp->devname));
	inp->dom = dom;
	spin_lock_init(&inp->lock);

	inp->misc.minor = MISC_DYNAMIC_MINOR;
	inp->misc.name = inp->devname;
	inp->misc.fops = &fki_input_fops;
	inp->misc.mode = 0666;

	err = misc_register(&inp->misc);
	if (err) {
		kfree(inp);
		return err;
	}
	dom->inp = inp;
	pr_info("fki: registered live HID input ring /dev/%s\n", inp->devname);
	return 0;
}
EXPORT_SYMBOL(fki_dom_input_register);

void fki_dom_input_unregister(struct fki_domain *dom)
{
	struct fki_input_dev *inp;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->inp)
		return;
	inp = dom->inp;
	dom->inp = NULL;
	misc_deregister(&inp->misc);
	kfree(inp);
}
EXPORT_SYMBOL(fki_dom_input_unregister);

long fki_dom_input_read(struct fki_domain *dom, void *buf, unsigned long len)
{
	struct fki_input_dev *inp;
	unsigned long flags;
	unsigned int avail, take, i;
	unsigned char *dst = buf;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->inp || !buf)
		return 0;

	inp = dom->inp;
	len &= ~7UL;
	if (!len)
		return 0;

	spin_lock_irqsave(&inp->lock, flags);
	avail = inp->head - inp->tail;
	take = (unsigned int)min_t(unsigned long, len, (unsigned long)avail) & ~7U;
	for (i = 0; i < take; i++)
		dst[i] = inp->ring[(inp->tail + i) & (FKI_INPUT_RING_SZ - 1)];
	inp->tail += take;
	spin_unlock_irqrestore(&inp->lock, flags);

	return (long)take;
}
EXPORT_SYMBOL(fki_dom_input_read);

/* ---- Optional QEMU IVSHMEM zero-copy host shared memory (Milestone 10) ---- */

static struct pci_dev *fki_ivsh_pdev;
static u64 fki_ivsh_pa;
static unsigned long fki_ivsh_sz;
static void *fki_ivsh_va;
static struct fki_region fki_ivsh_cma;
static bool fki_ivsh_from_cma;
static bool fki_ivsh_misc_reg;
static unsigned long native_shm_mb;
module_param(native_shm_mb, ulong, 0444);
MODULE_PARM_DESC(native_shm_mb, "Bare-metal CMA shared memory MiB exposed as /dev/fki-ivshmem (e.g. 512)");

static int fki_ivsh_mmap(struct file *filp, struct vm_area_struct *vma)
{
	unsigned long off = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long len = vma->vm_end - vma->vm_start;

	if (!fki_ivsh_pa || !fki_ivsh_sz)
		return -ENODEV;
	if (off > fki_ivsh_sz || len > fki_ivsh_sz - off)
		return -EINVAL;
	return remap_pfn_range(vma, vma->vm_start,
			       (fki_ivsh_pa >> PAGE_SHIFT) + vma->vm_pgoff,
			       len, vma->vm_page_prot);
}

static const struct file_operations fki_ivsh_fops = {
	.owner = THIS_MODULE,
	.mmap  = fki_ivsh_mmap,
};

static struct miscdevice fki_ivsh_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = "fki-ivshmem",
	.fops  = &fki_ivsh_fops,
	.mode  = 0666,
};

void fki_ivshmem_init(void)
{
	struct pci_dev *pdev;
	resource_size_t start, len;
	int err;

	pdev = pci_get_device(FKI_IVSHMEM_PCI_VENDOR, FKI_IVSHMEM_PCI_DEVICE, NULL);
	if (!pdev) {
		if (native_shm_mb >= 192UL) {
			err = fki_contig_alloc(native_shm_mb << 20, &fki_ivsh_cma);
			if (err) {
				pr_warn("fki: native_shm_mb=%lu CMA alloc failed (%d)\n", native_shm_mb, err);
				return;
			}
			fki_ivsh_from_cma = true;
			fki_ivsh_pa = fki_ivsh_cma.pa;
			fki_ivsh_va = fki_ivsh_cma.va;
			fki_ivsh_sz = fki_ivsh_cma.size;
			((u32 *)fki_ivsh_va)[0] = FKI_IVSHMEM_MAGIC;
			((u32 *)fki_ivsh_va)[1] = FKI_IVSHMEM_VERSION;
			err = misc_register(&fki_ivsh_misc);
			if (err)
				pr_warn("fki: /dev/fki-ivshmem register failed (%d)\n", err);
			else
				fki_ivsh_misc_reg = true;
			pr_info("fki: native bare-metal SHM active (/dev/fki-ivshmem): pa=0x%llx size=%lu MiB\n",
				(unsigned long long)fki_ivsh_pa, fki_ivsh_sz >> 20);
		}
		return;
	}
	err = pci_enable_device(pdev);
	if (err) {
		pr_warn("fki: ivshmem pci_enable_device failed (%d)\n", err);
		pci_dev_put(pdev);
		return;
	}
	start = pci_resource_start(pdev, 2);
	len = pci_resource_len(pdev, 2);
	if (!start || len < (192UL << 20)) {
		pr_warn("fki: ivshmem BAR2 too small (%llu MiB)\n", (unsigned long long)(len >> 20));
		pci_dev_put(pdev);
		return;
	}
	fki_ivsh_va = memremap(start, (size_t)len, MEMREMAP_WB);
	if (!fki_ivsh_va) {
		pr_warn("fki: ivshmem memremap(MEMREMAP_WB) failed\n");
		pci_dev_put(pdev);
		return;
	}
	fki_ivsh_pdev = pdev;
	fki_ivsh_pa = (u64)start;
	fki_ivsh_sz = (unsigned long)len;
	/* Stamp magic into header page */
	((u32 *)fki_ivsh_va)[0] = FKI_IVSHMEM_MAGIC;
	((u32 *)fki_ivsh_va)[1] = FKI_IVSHMEM_VERSION;
	pr_info("fki: IVSHMEM zero-copy host RAM active: pa=0x%llx size=%lu MiB (WB)\n",
		(unsigned long long)fki_ivsh_pa, fki_ivsh_sz >> 20);
}

void fki_ivshmem_exit(void)
{
	if (fki_ivsh_misc_reg) {
		misc_deregister(&fki_ivsh_misc);
		fki_ivsh_misc_reg = false;
	}
	if (fki_ivsh_from_cma) {
		fki_contig_free(&fki_ivsh_cma);
		fki_ivsh_from_cma = false;
		fki_ivsh_va = NULL;
	} else if (fki_ivsh_va) {
		memunmap(fki_ivsh_va);
		fki_ivsh_va = NULL;
	}
	if (fki_ivsh_pdev) {
		pci_dev_put(fki_ivsh_pdev);
		fki_ivsh_pdev = NULL;
	}
	fki_ivsh_pa = 0;
	fki_ivsh_sz = 0;
}

int fki_ivshmem_slice(unsigned long offset, unsigned long bytes, fki_u64 *out_pa, void **out_va)
{
	if (!fki_ivsh_va || !fki_ivsh_sz)
		return -ENODEV;
	if (offset > fki_ivsh_sz || bytes > fki_ivsh_sz - offset)
		return -EINVAL;
	if (out_pa)
		*out_pa = fki_ivsh_pa + (fki_u64)offset;
	if (out_va)
		*out_va = (u8 *)fki_ivsh_va + offset;
	return 0;
}
EXPORT_SYMBOL(fki_ivshmem_slice);

/* ---- Zero-copy per-window surface pool (/dev/fki-<dom>-winsurf, Milestone 9) ---- */

struct fki_winsurf_dev {
	struct miscdevice misc;
	char devname[32];
	struct fki_winsurf_info info;
	void *va;
	fki_u64 pa;
	unsigned long pfn;
	bool is_ivshmem;
};

static long fki_winsurf_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct fki_winsurf_dev *ws = container_of(file->private_data, struct fki_winsurf_dev, misc);

	if (cmd == FKI_WINSURF_GET_INFO) {
		if (copy_to_user((void __user *)arg, &ws->info, sizeof(ws->info)))
			return -EFAULT;
		return 0;
	}
	return -ENOTTY;
}

static int fki_winsurf_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct fki_winsurf_dev *ws = container_of(file->private_data, struct fki_winsurf_dev, misc);
	unsigned long off = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long len = vma->vm_end - vma->vm_start;

	if (!ws->va || off >= ws->info.size || len > ws->info.size - off)
		return -EINVAL;

	if (ws->is_ivshmem) {
		vm_flags_set(vma, VM_IO | VM_DONTEXPAND | VM_DONTDUMP);
		return remap_pfn_range(vma, vma->vm_start, ws->pfn + vma->vm_pgoff,
				       len, vma->vm_page_prot);
	}
	return remap_vmalloc_range(vma, ws->va, vma->vm_pgoff);
}

static const struct file_operations fki_winsurf_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = fki_winsurf_ioctl,
	.mmap           = fki_winsurf_mmap,
};

int fki_dom_winsurf_register(struct fki_domain *dom, const char *devname, unsigned long bytes)
{
	struct fki_winsurf_dev *ws;
	unsigned long sz = PAGE_ALIGN(bytes);
	int err;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !devname || !sz)
		return -EINVAL;
	if (dom->winsurf)
		fki_dom_winsurf_unregister(dom);

	ws = kzalloc(sizeof(*ws), GFP_KERNEL);
	if (!ws)
		return -ENOMEM;

	if (strcmp(devname, "fki-nt-winsurf") == 0 &&
	    fki_ivshmem_slice(FKI_IVSHMEM_NT_WS_OFF, sz, &ws->pa, &ws->va) == 0) {
		ws->is_ivshmem = true;
		ws->pfn = (unsigned long)(ws->pa >> PAGE_SHIFT);
		memset(ws->va, 0, sz);
	} else if (strcmp(devname, "fki-xnu-winsurf") == 0 &&
		   fki_ivshmem_slice(FKI_IVSHMEM_XNU_WS_OFF, sz, &ws->pa, &ws->va) == 0) {
		ws->is_ivshmem = true;
		ws->pfn = (unsigned long)(ws->pa >> PAGE_SHIFT);
		memset(ws->va, 0, sz);
	} else {
		ws->va = vmalloc_user(sz);
		if (!ws->va) {
			kfree(ws);
			return -ENOMEM;
		}
	}

	strscpy(ws->devname, devname, sizeof(ws->devname));
	ws->info.size = sz;
	ws->misc.minor = MISC_DYNAMIC_MINOR;
	ws->misc.name = ws->devname;
	ws->misc.fops = &fki_winsurf_fops;
	ws->misc.mode = 0666;

	err = misc_register(&ws->misc);
	if (err) {
		if (!ws->is_ivshmem)
			vfree(ws->va);
		kfree(ws);
		return err;
	}
	dom->winsurf = ws;
	pr_info("fki: registered per-window surface pool /dev/%s (%lu MiB %s)\n",
		ws->devname, sz >> 20, ws->is_ivshmem ? "IVSHMEM zero-copy" : "vmalloc_user");
	return 0;
}
EXPORT_SYMBOL(fki_dom_winsurf_register);

void fki_dom_winsurf_unregister(struct fki_domain *dom)
{
	struct fki_winsurf_dev *ws;

	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->winsurf)
		return;
	ws = dom->winsurf;
	dom->winsurf = NULL;
	misc_deregister(&ws->misc);
	if (ws->va && !ws->is_ivshmem)
		vfree(ws->va);
	kfree(ws);
}
EXPORT_SYMBOL(fki_dom_winsurf_unregister);

void *fki_dom_winsurf_va(struct fki_domain *dom, unsigned long *out_bytes)
{
	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->winsurf) {
		if (out_bytes) *out_bytes = 0;
		return NULL;
	}
	if (out_bytes)
		*out_bytes = (unsigned long)dom->winsurf->info.size;
	return dom->winsurf->va;
}
EXPORT_SYMBOL(fki_dom_winsurf_va);
