// SPDX-License-Identifier: GPL-2.0-only
/*
 * Per-domain host calls: message channel from a foreign kernel to a Linux user process.
 * Default domain: /dev/xnu-hostcall. Named domains: /dev/fki-<name>-hostcall.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/anon_inodes.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#define HC_MAX ((8UL << 20) + 4096)
#define HC_TIMEOUT (120 * HZ)

struct xnu_hostcall_xlate {
	__u64 va, len;
	__u64 out;
	__u64 max;
};
#define XNU_HOSTCALL_XLATE _IOWR('X', 1, struct xnu_hostcall_xlate)
struct xnu_hostcall_range {
	__u64 va, len;
};
#define XNU_HOSTCALL_PIN _IOW('X', 2, struct xnu_hostcall_range)
#define XNU_HOSTCALL_UNPIN _IOW('X', 3, struct xnu_hostcall_range)
#define HC_PIN_MAX ((1UL << 30) >> PAGE_SHIFT)
struct xnu_hostcall_foreign {
	__u64 ranges;
	__u64 count;
};
#define XNU_HOSTCALL_FOREIGN _IOW('X', 4, struct xnu_hostcall_foreign)
#define XNU_HOSTCALL_FOREIGN_HELD _IOW('X', 5, struct xnu_hostcall_foreign)

struct fki_hc_dev {
	struct fki_domain *dom;
	wait_queue_head_t req_wait;
	wait_queue_head_t done_wait;
	spinlock_t lock;
	struct mutex mutex;
	void *buf;
	unsigned long len;
	u64 seq;
	u64 seq_gen;
	int state;			/* 0 idle, 1 request waiting, 2 read by service, 3 replied */
	long result;
	int open;
	int copying;
	struct miscdevice dev;
	char name[32];
};

struct hc_pin { struct list_head link; unsigned long va, n; struct page **pages; };
struct hc_file { struct fki_hc_dev *hc; struct mutex lock; struct list_head pins; };
struct hc_call { struct fki_hc_dev *hc; const void *req; unsigned long len; void *reply; unsigned long max; long result; };

static void hc_call_body(void *p)
{
	struct hc_call *c = p;
	struct fki_hc_dev *hc = c->hc;
	long r;

	local_irq_enable();
	preempt_enable();
	mutex_lock(&hc->mutex);
	if (!hc->buf)
		hc->buf = kvmalloc(HC_MAX, GFP_KERNEL);
	if (!hc->buf || c->len > HC_MAX) {
		r = hc->buf ? -EMSGSIZE : -ENOMEM;
		goto out;
	}
	preempt_disable(); local_irq_disable();
	memcpy(hc->buf, c->req, c->len);
	local_irq_enable(); preempt_enable();
	spin_lock(&hc->lock);
	if (!hc->open) {
		spin_unlock(&hc->lock);
		r = -ENODEV;
		goto out;
	}
	hc->len = c->len;
	hc->seq = ++hc->seq_gen;
	hc->state = 1;
	spin_unlock(&hc->lock);
	wake_up_interruptible(&hc->req_wait);
	wait_event_timeout(hc->done_wait, READ_ONCE(hc->state) == 3 || !READ_ONCE(hc->open), HC_TIMEOUT);
	spin_lock(&hc->lock);
	while (hc->copying) {
		spin_unlock(&hc->lock);
		wait_event(hc->done_wait, !READ_ONCE(hc->copying));
		spin_lock(&hc->lock);
	}
	if (hc->state != 3) {
		r = hc->open ? -ETIMEDOUT : -ENODEV;
		hc->state = 0; hc->seq = 0;
		spin_unlock(&hc->lock);
		goto out;
	}
	spin_unlock(&hc->lock);
	r = hc->result;
	if (r >= 0) {
		unsigned long n = min_t(unsigned long, hc->len, c->max);
		preempt_disable(); local_irq_disable();
		memcpy(c->reply, hc->buf, n);
		local_irq_enable(); preempt_enable();
		r = hc->len > c->max ? -EMSGSIZE : (long)n;
	}
	spin_lock(&hc->lock);
	hc->state = 0; hc->seq = 0;
	spin_unlock(&hc->lock);
out:
	mutex_unlock(&hc->mutex);
	preempt_disable();
	local_irq_disable();
	c->result = r;
}

long fki_hc_call(struct fki_hc_dev *hc, const void *req, unsigned long len, void *reply, unsigned long max)
{
	struct hc_call c = { hc, req, len, reply, max, -EIO };

	if (!hc)
		return -ENODEV;
	fki_linux_runs_ext(hc_call_body, &c);
	return c.result;
}

long fki_dom_hostcall(struct fki_domain *dom, const void *req, unsigned long len, void *reply, unsigned long max)
{
	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->hc)
		return -ENODEV;
	return fki_hc_call(dom->hc, req, len, reply, max);
}
EXPORT_SYMBOL(fki_dom_hostcall);

long fki_hostcall(const void *req, unsigned long len, void *reply, unsigned long max)
{
	return fki_dom_hostcall(NULL, req, len, reply, max);
}
EXPORT_SYMBOL(fki_hostcall);

static ssize_t hc_read(struct file *f, char __user *buf, size_t n, loff_t *off)
{
	struct hc_file *hf = f->private_data;
	struct fki_hc_dev *hc = hf->hc;
	unsigned long len;
	u64 seq;
	int err;

	err = wait_event_interruptible(hc->req_wait, READ_ONCE(hc->state) == 1);
	if (err)
		return err;
	spin_lock(&hc->lock);
	if (hc->state != 1 || n < 8 + hc->len) {
		err = hc->state != 1 ? -EAGAIN : -EMSGSIZE;
		spin_unlock(&hc->lock);
		return err;
	}
	hc->state = 2;
	seq = hc->seq;
	len = hc->len;
	hc->copying = 1;
	spin_unlock(&hc->lock);
	if (copy_to_user(buf, &seq, 8) || copy_to_user(buf + 8, hc->buf, len))
		err = -EFAULT;
	spin_lock(&hc->lock);
	hc->copying = 0;
	if (err)
		hc->state = 1;
	spin_unlock(&hc->lock);
	wake_up(&hc->done_wait);
	if (err)
		wake_up_interruptible(&hc->req_wait);
	return err ? err : 8 + len;
}

static ssize_t hc_write(struct file *f, const char __user *buf, size_t n, loff_t *off)
{
	struct hc_file *hf = f->private_data;
	struct fki_hc_dev *hc = hf->hc;
	u64 seq;
	int err = 0;

	if (n < 8 || n - 8 > HC_MAX)
		return -EINVAL;
	if (copy_from_user(&seq, buf, 8))
		return -EFAULT;
	spin_lock(&hc->lock);
	if (hc->state != 2 || seq != hc->seq || hc->copying) {
		spin_unlock(&hc->lock);
		return -ESTALE;
	}
	hc->copying = 1;
	spin_unlock(&hc->lock);
	if (copy_from_user(hc->buf, buf + 8, n - 8))
		err = -EFAULT;
	spin_lock(&hc->lock);
	hc->copying = 0;
	if (!err) {
		hc->len = n - 8;
		hc->result = 0;
		hc->state = 3;
	}
	spin_unlock(&hc->lock);
	wake_up(&hc->done_wait);
	return err ? err : n;
}

static int hc_device_pfn(struct vm_area_struct *vma, unsigned long va, unsigned long *pfn)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 12, 0)
	struct follow_pfnmap_args args = { .vma = vma, .address = va };
	int err = follow_pfnmap_start(&args);

	if (err)
		return err;
	*pfn = args.pfn;
	follow_pfnmap_end(&args);
	return 0;
#else
	return follow_pfn(vma, va, pfn);
#endif
}

static long hc_xlate_one(struct mm_struct *mm, unsigned long va, u64 *pa)
{
	struct vm_area_struct *vma = vma_lookup(mm, va);
	struct page *pg;

	if (!vma)
		return -EFAULT;
	if (vma->vm_flags & (VM_IO | VM_PFNMAP)) {
		unsigned long pfn;
		int err = hc_device_pfn(vma, va, &pfn);

		if (err)
			return err;
		*pa = (u64)pfn << PAGE_SHIFT;
		return 0;
	}
	if (get_user_pages_remote(mm, va, 1, FOLL_WRITE, &pg, NULL) != 1)
		return -EFAULT;
	*pa = page_to_phys(pg);
	put_page(pg);
	return 0;
}

static long hc_xlate(struct xnu_hostcall_xlate __user *ua)
{
	struct xnu_hostcall_xlate a;
	struct mm_struct *mm = current->mm;
	unsigned long i, k, n;
	u64 pa[64];
	long err = 0;

	if (copy_from_user(&a, ua, sizeof(a)))
		return -EFAULT;
	if ((a.va | a.len) & (PAGE_SIZE - 1))
		return -EINVAL;
	n = a.len >> PAGE_SHIFT;
	if (n > a.max)
		return -E2BIG;
	for (i = 0; i < n && !err; i += k) {
		mmap_read_lock(mm);
		for (k = 0; k < ARRAY_SIZE(pa) && i + k < n && !err; k++)
			err = hc_xlate_one(mm, a.va + ((i + k) << PAGE_SHIFT), &pa[k]);
		mmap_read_unlock(mm);
		if (!err && copy_to_user((u64 __user *)a.out + i, pa, k * sizeof(*pa)))
			err = -EFAULT;
	}
	return err;
}

static void hc_pin_free(struct hc_pin *p)
{
	unpin_user_pages_dirty_lock(p->pages, p->n, true);
	kvfree(p->pages);
	kfree(p);
}

static int hc_range_is_device(unsigned long va, unsigned long len)
{
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;
	unsigned long at = va;
	int dev = 0;

	mmap_read_lock(mm);
	while (at < va + len) {
		vma = vma_lookup(mm, at);
		if (!vma)
			break;
		if (vma->vm_flags & (VM_IO | VM_PFNMAP)) {
			dev = 1;
			break;
		}
		at = vma->vm_end;
	}
	mmap_read_unlock(mm);
	return dev;
}

static long hc_pin(struct hc_file *hf, unsigned int cmd, struct xnu_hostcall_range __user *ua)
{
	struct xnu_hostcall_range a;
	struct hc_pin *p, *found = NULL;
	long got;

	if (copy_from_user(&a, ua, sizeof(a)))
		return -EFAULT;
	if (cmd == XNU_HOSTCALL_UNPIN) {
		mutex_lock(&hf->lock);
		list_for_each_entry(p, &hf->pins, link)
			if (p->va == a.va) {
				found = p;
				list_del(&p->link);
				break;
			}
		mutex_unlock(&hf->lock);
		if (!found)
			return -ENOENT;
		hc_pin_free(found);
		return 0;
	}
	if (((a.va | a.len) & (PAGE_SIZE - 1)) || !a.len || (a.len >> PAGE_SHIFT) > HC_PIN_MAX)
		return -EINVAL;
	if (a.va + a.len < a.va)
		return -EINVAL;
	if (hc_range_is_device(a.va, a.len))
		return -EOPNOTSUPP;
	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->va = a.va;
	p->n = a.len >> PAGE_SHIFT;
	p->pages = kvmalloc_array(p->n, sizeof(*p->pages), GFP_KERNEL);
	if (!p->pages) {
		kfree(p);
		return -ENOMEM;
	}
	got = pin_user_pages_fast(p->va, p->n, FOLL_WRITE | FOLL_LONGTERM, p->pages);
	if (got != p->n) {
		if (got > 0)
			unpin_user_pages(p->pages, got);
		kvfree(p->pages);
		kfree(p);
		return got < 0 ? got : -EFAULT;
	}
	mutex_lock(&hf->lock);
	list_add(&p->link, &hf->pins);
	mutex_unlock(&hf->lock);
	return 0;
}

struct hc_foreign { unsigned long n; struct page *pages[]; };

static int hc_foreign_mmap(struct file *f, struct vm_area_struct *vma)
{
	struct hc_foreign *m = f->private_data;
	unsigned long n = vma_pages(vma), i;
	int err;

	if (!(vma->vm_flags & VM_SHARED) || vma->vm_pgoff > m->n || n > m->n - vma->vm_pgoff)
		return -EINVAL;
	vm_flags_set(vma, VM_MIXEDMAP | VM_DONTEXPAND | VM_DONTDUMP);
	for (i = 0; i < n; i++) {
		err = vm_insert_page(vma, vma->vm_start + (i << PAGE_SHIFT), m->pages[vma->vm_pgoff + i]);
		if (err)
			return err;
	}
	return 0;
}

static void hc_foreign_free(struct hc_foreign *m)
{
	unsigned long i;

	for (i = 0; i < m->n; i++)
		put_page(m->pages[i]);
	kvfree(m);
}

static int hc_foreign_release(struct inode *i, struct file *f)
{
	hc_foreign_free(f->private_data);
	return 0;
}

static const struct file_operations hc_foreign_fops = {
	.owner = THIS_MODULE,
	.mmap = hc_foreign_mmap,
	.release = hc_foreign_release,
	.llseek = noop_llseek,
};

static long hc_foreign(struct xnu_hostcall_foreign __user *ua)
{
	struct xnu_hostcall_foreign a;
	struct xnu_hostcall_range r;
	struct hc_foreign *m;
	unsigned long i, k, n = 0;
	long fd;

	if (copy_from_user(&a, ua, sizeof(a)))
		return -EFAULT;
	if (!a.count || a.count > HC_PIN_MAX)
		return -EINVAL;
	for (i = 0; i < a.count; i++) {
		if (copy_from_user(&r, (struct xnu_hostcall_range __user *)a.ranges + i, sizeof(r)))
			return -EFAULT;
		if (((r.va | r.len) & (PAGE_SIZE - 1)) || !r.len || (r.len >> PAGE_SHIFT) > HC_PIN_MAX - n)
			return -EINVAL;
		n += r.len >> PAGE_SHIFT;
	}
	m = kvzalloc(struct_size(m, pages, n), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	for (i = 0; i < a.count; i++) {
		if (copy_from_user(&r, (struct xnu_hostcall_range __user *)a.ranges + i, sizeof(r))) {
			hc_foreign_free(m);
			return -EFAULT;
		}
		for (k = 0; k < r.len >> PAGE_SHIFT; k++) {
			struct page *pg = m->n < n ? fki_foreign_page(r.va + (k << PAGE_SHIFT)) : NULL;

			if (!pg) {
				pr_warn_ratelimited("fki: a host service asked for the page at %#llx, which is not the foreign kernel's\n",
						    r.va + (k << PAGE_SHIFT));
				hc_foreign_free(m);
				return -EFAULT;
			}
			m->pages[m->n++] = pg;
		}
	}
	if (m->n != n) {
		hc_foreign_free(m);
		return -EFAULT;
	}
	fd = anon_inode_getfd("fki-foreign", &hc_foreign_fops, m, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		hc_foreign_free(m);
	return fd;
}

static long hc_foreign_held(struct xnu_hostcall_foreign __user *ua)
{
	struct xnu_hostcall_foreign a;
	struct xnu_hostcall_range r;
	unsigned long i, k, n = 0;

	if (copy_from_user(&a, ua, sizeof(a)))
		return -EFAULT;
	if (!a.count || a.count > HC_PIN_MAX)
		return -EINVAL;
	for (i = 0; i < a.count; i++) {
		if (copy_from_user(&r, (struct xnu_hostcall_range __user *)a.ranges + i, sizeof(r)))
			return -EFAULT;
		if (((r.va | r.len) & (PAGE_SIZE - 1)) || !r.len || (r.len >> PAGE_SHIFT) > HC_PIN_MAX - n)
			return -EINVAL;
		n += r.len >> PAGE_SHIFT;
		for (k = 0; k < r.len >> PAGE_SHIFT; k++) {
			int held = fki_foreign_held(r.va + (k << PAGE_SHIFT));

			if (held)
				return held;
		}
	}
	return 0;
}

static long hc_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	if (cmd == XNU_HOSTCALL_FOREIGN_HELD)
		return hc_foreign_held((struct xnu_hostcall_foreign __user *)arg);
	if (cmd == XNU_HOSTCALL_FOREIGN)
		return hc_foreign((struct xnu_hostcall_foreign __user *)arg);
	if (cmd == XNU_HOSTCALL_XLATE)
		return hc_xlate((struct xnu_hostcall_xlate __user *)arg);
	if (cmd == XNU_HOSTCALL_PIN || cmd == XNU_HOSTCALL_UNPIN)
		return hc_pin(f->private_data, cmd, (struct xnu_hostcall_range __user *)arg);
	return -ENOTTY;
}

static int hc_dev_open(struct inode *i, struct file *f)
{
	struct fki_hc_dev *hc = container_of(f->private_data, struct fki_hc_dev, dev);
	struct hc_file *hf = kzalloc(sizeof(*hf), GFP_KERNEL);

	if (!hf)
		return -ENOMEM;
	hf->hc = hc;
	mutex_init(&hf->lock);
	INIT_LIST_HEAD(&hf->pins);
	f->private_data = hf;
	spin_lock(&hc->lock);
	hc->open++;
	spin_unlock(&hc->lock);
	return 0;
}

static int hc_dev_release(struct inode *i, struct file *f)
{
	struct hc_file *hf = f->private_data;
	struct fki_hc_dev *hc = hf->hc;
	struct hc_pin *p, *next;

	list_for_each_entry_safe(p, next, &hf->pins, link)
		hc_pin_free(p);
	kfree(hf);
	spin_lock(&hc->lock);
	hc->open--;
	spin_unlock(&hc->lock);
	wake_up(&hc->done_wait);
	return 0;
}

static const struct file_operations hc_fops = {
	.owner = THIS_MODULE,
	.open = hc_dev_open,
	.release = hc_dev_release,
	.read = hc_read,
	.write = hc_write,
	.unlocked_ioctl = hc_ioctl,
	.llseek = noop_llseek,
};

struct fki_hc_dev *fki_hc_create(struct fki_domain *dom, const char *devname)
{
	struct fki_hc_dev *hc;
	int err;

	hc = kzalloc(sizeof(*hc), GFP_KERNEL);
	if (!hc)
		return ERR_PTR(-ENOMEM);
	hc->dom = dom;
	init_waitqueue_head(&hc->req_wait);
	init_waitqueue_head(&hc->done_wait);
	spin_lock_init(&hc->lock);
	mutex_init(&hc->mutex);
	strscpy(hc->name, devname, sizeof(hc->name));
	hc->dev.minor = MISC_DYNAMIC_MINOR;
	hc->dev.name = hc->name;
	hc->dev.fops = &hc_fops;
	hc->dev.mode = 0600;
	err = misc_register(&hc->dev);
	if (err) {
		kfree(hc);
		return ERR_PTR(err);
	}
	return hc;
}

void fki_hc_destroy(struct fki_hc_dev *hc)
{
	if (!hc)
		return;
	misc_deregister(&hc->dev);
	kvfree(hc->buf);
	hc->buf = NULL;
	kfree(hc);
}
