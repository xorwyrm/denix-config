// SPDX-License-Identifier: GPL-2.0-only
/*
 * Zero-copy linear framebuffer misc device (/dev/fki-<dom>-fb) and
 * low-latency live HID input ring device (/dev/fki-<dom>-input).
 */
#include "fki.h"
#include "fki_internal.h"
#include "../seamless/fki_seamless.h"
#include "fki_surface.h"
#include <linux/dma-buf.h>
#include <linux/mutex.h>
#include <linux/cred.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/module.h>
#include <linux/scatterlist.h>
#include <linux/version.h>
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

/* Only the user launching this Trike session may import application
 * memory, even on systems with permissive legacy winsurf device rules. */
static unsigned int surface_uid = ~0U;
module_param(surface_uid, uint, 0400);

struct fki_winsurf_dev {
	struct mutex surface_gate;
	struct fki_surface_lease *leases;
	fki_surface_validate_fn validate;
	void *dynamic_lock;
	struct kref ref;
	bool retired;
	struct miscdevice misc;
	char devname[32];
	struct fki_winsurf_info info;
	void *va;
	fki_u64 pa;
	unsigned long pfn;
	bool is_ivshmem;
};

/* An open surface device (including a VMA) can outlive the XNU domain. */
static void fki_winsurf_free(struct kref *ref)
{
	struct fki_winsurf_dev *ws = container_of(ref, struct fki_winsurf_dev, ref);

	if (ws->leases)
		free_pages_exact(ws->leases, FKI_LEASE_SLOTS * sizeof(*ws->leases));
	if (!ws->is_ivshmem)
		vfree(ws->va);
	kfree(ws);
}

static int fki_winsurf_open(struct inode *inode, struct file *file)
{
	struct fki_winsurf_dev *ws = container_of(file->private_data, struct fki_winsurf_dev, misc);

	kref_get(&ws->ref);
	return 0;
}

static int fki_winsurf_close(struct inode *inode, struct file *file)
{
	struct fki_winsurf_dev *ws = container_of(file->private_data, struct fki_winsurf_dev, misc);

	kref_put(&ws->ref, fki_winsurf_free);
	return 0;
}

fki_u64 fki_dom_surface_table(struct fki_domain *dom, fki_surface_validate_fn validate, void *lock)
{
	struct fki_winsurf_dev *ws = dom ? dom->winsurf : NULL;
	fki_u64 pa = 0;

	if (!ws || !ws->is_ivshmem || surface_uid == ~0U || !validate || !lock)
		return 0;
	mutex_lock(&ws->surface_gate);
	if (!ws->retired && !ws->leases) {
		ws->leases = alloc_pages_exact(FKI_LEASE_SLOTS * sizeof(*ws->leases),
					       GFP_KERNEL | __GFP_ZERO | __GFP_NOWARN | __GFP_NORETRY);
		if (ws->leases) {
			ws->validate = validate;
			ws->dynamic_lock = lock;
			pa = virt_to_phys(ws->leases);
		}
	}
	mutex_unlock(&ws->surface_gate);
	return pa;
}
EXPORT_SYMBOL(fki_dom_surface_table);

struct fki_export_range {
	__u64 offset, length;
};
#define FKI_WINSURF_EXPORT _IOW(FKI_FB_IOC_MAGIC, 3, struct fki_export_range)

#ifdef CONFIG_DMA_SHARED_BUFFER
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
MODULE_IMPORT_NS("DMA_BUF");
#else
MODULE_IMPORT_NS(DMA_BUF);
#endif

struct fki_source {
	struct fki_winsurf_dev *ws;
	struct fki_surface_lease *lease;
	unsigned int count;
	struct page *pages[];
};

static const struct dma_buf_ops fki_source_ops;

/* The producer writes from XNU, outside Linux's CPU access callbacks. Only
 * coherent, direct mappings can therefore be reused across presentations. */
static struct sg_table *fki_surface_map(struct dma_buf_attachment *att,
					enum dma_data_direction dir)
{
	struct page *first = att->dmabuf->priv;
	struct fki_source *source = att->dmabuf->ops == &fki_source_ops ? att->dmabuf->priv : NULL;
	unsigned int npages = att->dmabuf->size >> PAGE_SHIFT;
	struct sg_table *table;
	struct scatterlist *sg;
	unsigned int i;
	int err;

	table = kmalloc(sizeof(*table), GFP_KERNEL);
	if (!table)
		return ERR_PTR(-ENOMEM);
	err = sg_alloc_table(table, npages, GFP_KERNEL);
	if (err)
		goto free_table;
	for_each_sgtable_sg(table, sg, i)
		sg_set_page(sg, source ? source->pages[i] : nth_page(first, i), PAGE_SIZE, 0);

	err = dma_map_sgtable(att->dev, table, dir, 0);
	if (err)
		goto free_sg;
	for_each_sgtable_dma_sg(table, sg, i) {
		if (dma_need_sync(att->dev, sg_dma_address(sg))) {
			dma_unmap_sgtable(att->dev, table, dir, DMA_ATTR_SKIP_CPU_SYNC);
			err = -EOPNOTSUPP;
			goto free_sg;
		}
	}
	return table;

free_sg:
	sg_free_table(table);
free_table:
	kfree(table);
	return ERR_PTR(err);
}

static void fki_surface_unmap(struct dma_buf_attachment *att, struct sg_table *table,
			      enum dma_data_direction dir)
{
	dma_unmap_sgtable(att->dev, table, dir, 0);
	sg_free_table(table);
	kfree(table);
}

static int fki_surface_mmap(struct dma_buf *buf, struct vm_area_struct *vma)
{
	struct page *first = buf->priv;

	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;
	/* dma-buf core checks the offset and size against the exported range. */
	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP);
	return remap_pfn_range(vma, vma->vm_start, page_to_pfn(first) + vma->vm_pgoff,
			       vma->vm_end - vma->vm_start, vma->vm_page_prot);
}

static void fki_surface_release(struct dma_buf *buf)
{
	/* priv points into the native pool. The dma-buf core holds THIS_MODULE
	 * until after release, so fki_ivshmem_exit cannot free those pages. */
}

static const struct dma_buf_ops fki_surface_ops = {
	.map_dma_buf = fki_surface_map,
	.unmap_dma_buf = fki_surface_unmap,
	.mmap = fki_surface_mmap,
	.release = fki_surface_release,
};

static void fki_source_release(struct dma_buf *buf)
{
	struct fki_source *src = buf->priv;
	unsigned int i;

	for (i = 0; i < src->count; ++i)
		put_page(src->pages[i]);
	/* XnuHost may now unwire the source. No callbacks into an unloaded
	 * xnu.ko, even if an importer outlives the whole session. */
	smp_store_release(&src->lease->token, 0);
	kref_put(&src->ws->ref, fki_winsurf_free);
	kvfree(src);
}

/* Source buffers are for the GPU only. No mmap of arbitrary XNU pages. */
static const struct dma_buf_ops fki_source_ops = {
	.map_dma_buf = fki_surface_map,
	.unmap_dma_buf = fki_surface_unmap,
	.release = fki_source_release,
};

static long fki_surface_import(struct fki_winsurf_dev *ws, unsigned long arg)
{
	DEFINE_DMA_BUF_EXPORT_INFO(info);
	struct fki_surface_request req;
	struct fki_surface_lease *lease;
	struct fki_source *src;
	struct dma_buf *buf;
	unsigned int i;
	int ret = -ESTALE;

	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (req.slot >= FKI_LEASE_SLOTS || !req.sequence || req.sequence >> 62 ||
	    !req.pages || req.pages > FKI_LEASE_PAGES)
		return -EINVAL;
	src = kvzalloc(struct_size(src, pages, req.pages), GFP_KERNEL);
	if (!src)
		return -ENOMEM;
	mutex_lock(&ws->surface_gate);
	if (!ws->validate || ws->retired)
		goto out;
	lease = &ws->leases[req.slot];
	if (cmpxchg(&lease->token, FKI_OFFER(req.sequence), FKI_READING(req.sequence)) !=
	    FKI_OFFER(req.sequence))
		goto out;
	fki_mutex_lock(ws->dynamic_lock);
	ret = lease->count == req.pages ? ws->validate(lease->pfns, req.pages) : -EMSGSIZE;
	if (ret) {
		fki_mutex_unlock(ws->dynamic_lock);
		smp_store_release(&lease->token, 0);
		goto out;
	}
	for (i = 0; i < req.pages; ++i) {
		src->pages[i] = pfn_to_page(lease->pfns[i]);
		get_page(src->pages[i]);
	}
	fki_mutex_unlock(ws->dynamic_lock);
	src->count = req.pages;
	src->ws = ws;
	src->lease = lease;
	kref_get(&ws->ref);
	mutex_unlock(&ws->surface_gate);
	info.ops = &fki_source_ops;
	info.priv = src;
	info.size = (size_t)req.pages << PAGE_SHIFT;
	info.flags = O_RDONLY;
	buf = dma_buf_export(&info);
	if (IS_ERR(buf)) {
		for (i = 0; i < src->count; ++i)
			put_page(src->pages[i]);
		smp_store_release(&lease->token, 0);
		kref_put(&ws->ref, fki_winsurf_free);
		kvfree(src);
		return PTR_ERR(buf);
	}
	ret = dma_buf_fd(buf, O_CLOEXEC);
	if (ret < 0)
		dma_buf_put(buf);
	return ret;
out:
	mutex_unlock(&ws->surface_gate);
	kvfree(src);
	return ret;
}

static long fki_winsurf_export(struct fki_winsurf_dev *ws, void __user *arg)
{
	DEFINE_DMA_BUF_EXPORT_INFO(info);
	struct fki_export_range range;
	struct dma_buf *buf;
	struct page *first;
	int fd;

	if (!fki_ivsh_from_cma || !ws->is_ivshmem ||
	    ws->pa != fki_ivsh_pa + FKI_IVSHMEM_XNU_WS_OFF ||
	    ws->info.size > FKI_WINSURF_POOL_BYTES)
		return -EOPNOTSUPP;
	if (copy_from_user(&range, arg, sizeof(range)))
		return -EFAULT;
	if (!range.length || !PAGE_ALIGNED(range.offset) || !PAGE_ALIGNED(range.length) ||
	    range.offset >= ws->info.size || range.length > ws->info.size - range.offset)
		return -EINVAL;

	first = pfn_to_page(ws->pfn + (range.offset >> PAGE_SHIFT));
	/* The optional reserved device-memory carve-out is not normal RAM. */
	if (is_zone_device_page(first))
		return -EOPNOTSUPP;
	info.ops = &fki_surface_ops;
	info.size = range.length;
	info.flags = O_RDWR;
	info.priv = first;
	buf = dma_buf_export(&info);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	fd = dma_buf_fd(buf, O_CLOEXEC);
	if (fd < 0)
		dma_buf_put(buf);
	return fd;
}
#endif

static long fki_winsurf_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct fki_winsurf_dev *ws = container_of(file->private_data, struct fki_winsurf_dev, misc);

	if (READ_ONCE(ws->retired))
		return -ENODEV;
#ifdef CONFIG_DMA_SHARED_BUFFER
	if (cmd == FKI_SURFACE_AVAILABLE || cmd == FKI_SURFACE_IMPORT) {
		if (!(file->f_mode & FMODE_WRITE) || surface_uid == ~0U ||
		    !uid_eq(current_euid(), make_kuid(&init_user_ns, surface_uid)))
			return -EACCES;
		if (!READ_ONCE(ws->leases))
			return -EOPNOTSUPP;
		return cmd == FKI_SURFACE_AVAILABLE ? 0 : fki_surface_import(ws, arg);
	}
	if (cmd == FKI_WINSURF_EXPORT) {
		if ((file->f_mode & (FMODE_READ | FMODE_WRITE)) != (FMODE_READ | FMODE_WRITE))
			return -EACCES;
		return fki_winsurf_export(ws, (void __user *)arg);
	}
#endif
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

	if (READ_ONCE(ws->retired))
		return -ENODEV;
	if (!ws->va || vma->vm_pgoff >= (ws->info.size >> PAGE_SHIFT) ||
	    len > ws->info.size - off)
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
	.open           = fki_winsurf_open,
	.release        = fki_winsurf_close,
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

	mutex_init(&ws->surface_gate);
	kref_init(&ws->ref);
	err = misc_register(&ws->misc);
	if (err) {
		kref_put(&ws->ref, fki_winsurf_free);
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
	mutex_lock(&ws->surface_gate);
	WRITE_ONCE(ws->retired, true);
	ws->validate = NULL;
	mutex_unlock(&ws->surface_gate);
	misc_deregister(&ws->misc);
	kref_put(&ws->ref, fki_winsurf_free);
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

/* Physical base of a domain's surface pool, or 0 when it is not physically contiguous. */
fki_u64 fki_dom_winsurf_pa(struct fki_domain *dom)
{
	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->winsurf || !dom->winsurf->is_ivshmem)
		return 0;
	return dom->winsurf->pa;
}
EXPORT_SYMBOL(fki_dom_winsurf_pa);
