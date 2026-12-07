// SPDX-License-Identifier: GPL-2.0-only
/*
 * Per-domain byte channels between a foreign kernel and Linux user processes (fki.h):
 * /dev/xnu-chan0..1 for the default domain, /dev/fki-<name>-chan0..N for created domains.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/uio.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#define CHAN_RING (1U << 18)		/* bytes each way; a power of two: the indices run free, as u32 */

struct chan_ring {
	u8 *buf;
	u32 head ____cacheline_aligned_in_smp;	/* bytes written, ever: the producer's */
	u32 tail ____cacheline_aligned_in_smp;	/* bytes read, ever: the consumer's */
};

#define ST_DEV		(1U << 0)	/* the device is open */
#define ST_FOREIGN	(1U << 1)	/* the foreign kernel's end is open */
#define ST_DEV_HUP	(1U << 2)	/* the device's stream is over: the foreign end, open with it, has closed */
#define ST_FOREIGN_HUP	(1U << 3)	/* the foreign end's stream is over: the device, open with it, has closed */
#define ST_HUP(end)	((end) << 2)
#define ST_PEER(end)	((end) ^ (ST_DEV | ST_FOREIGN))

struct chan {
	struct fki_domain *dom;
	unsigned int idx;
	struct chan_ring in, out;	/* to the foreign kernel, from it */
	raw_spinlock_t lock;
	unsigned int state;		/* ST_*: written under lock, with a release */
	wait_queue_head_t wait;		/* the device's readers, writers and pollers */
	struct mutex rd, wr;
	struct miscdevice dev;
	char name[32];
};

struct fki_chan_set {
	unsigned int count;
	struct chan chans[];
};

static u32 ring_bytes(const struct chan_ring *r)
{
	u32 tail = smp_load_acquire(&r->tail);
	u32 n = smp_load_acquire(&r->head) - tail;

	return min(n, CHAN_RING);
}

static u32 ring_room(const struct chan_ring *r)
{
	u32 head = smp_load_acquire(&r->head);
	u32 n = head - smp_load_acquire(&r->tail);

	return n > CHAN_RING ? CHAN_RING : CHAN_RING - n;
}

static int chan_tx(unsigned int state, unsigned int end)
{
	if (!(state & ST_PEER(end)) || (state & ST_HUP(end)))
		return -EPIPE;
	return !(state & ST_HUP(ST_PEER(end)));
}

static unsigned int chan_left(unsigned int state, unsigned int end)
{
	if ((state & ST_PEER(end)) && !(state & ST_HUP(end)))
		state |= ST_HUP(ST_PEER(end));
	return state & ~ST_HUP(end);
}

static int chan_end_open(struct chan *c, unsigned int end, struct chan_ring *rx)
{
	unsigned long flags;
	int err = -EBUSY;

	raw_spin_lock_irqsave(&c->lock, flags);
	if (!(c->state & end)) {
		WRITE_ONCE(rx->tail, rx->head);
		smp_store_release(&c->state, c->state | end);
		err = 0;
	}
	raw_spin_unlock_irqrestore(&c->lock, flags);
	return err;
}

static void chan_end_close(struct chan *c, unsigned int end)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&c->lock, flags);
	smp_store_release(&c->state, chan_left(c->state, end) & ~end);
	raw_spin_unlock_irqrestore(&c->lock, flags);
}

static int chan_publish(struct chan *c, struct chan_ring *r, unsigned int end, u32 n)
{
	unsigned long flags;
	int err = -EPIPE;

	raw_spin_lock_irqsave(&c->lock, flags);
	if (chan_tx(c->state, end) > 0) {
		smp_store_release(&r->head, r->head + n);
		err = 0;
	}
	raw_spin_unlock_irqrestore(&c->lock, flags);
	return err;
}

/* ---- the device's side ---- */

static void chan_event(struct chan *c)
{
	if (smp_load_acquire(&c->state) & ST_FOREIGN)
		fki_dom_event_raise(c->dom, FKI_EVENT_CHAN(c->idx));
}

static bool chan_dev_readable(struct chan *c)
{
	unsigned int state = smp_load_acquire(&c->state);

	return ring_bytes(&c->out) || (state & ST_DEV_HUP);
}

static bool chan_dev_writable(struct chan *c)
{
	int tx = chan_tx(smp_load_acquire(&c->state), ST_DEV);

	return tx < 0 || (tx && ring_room(&c->in));
}

static ssize_t chan_dev_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
	struct file *f = iocb->ki_filp;
	struct chan *c = f->private_data;
	struct chan_ring *r = &c->out;
	size_t n = iov_iter_count(to);
	u32 tail, k, o, first;
	ssize_t ret;

	if (!n)
		return 0;
	ret = mutex_lock_interruptible(&c->rd);
	if (ret)
		return ret;
	for (;;) {
		unsigned int state = smp_load_acquire(&c->state);

		k = ring_bytes(r);
		if (k)
			break;
		ret = 0;
		if (state & ST_DEV_HUP)
			goto out;
		ret = -EAGAIN;
		if (f->f_flags & O_NONBLOCK)
			goto out;
		ret = wait_event_interruptible(c->wait, chan_dev_readable(c));
		if (ret)
			goto out;
	}
	tail = r->tail;
	k = min_t(size_t, k, n);
	o = tail & (CHAN_RING - 1);
	first = min(k, CHAN_RING - o);
	ret = -EFAULT;
	if (copy_to_iter(r->buf + o, first, to) != first ||
	    copy_to_iter(r->buf, k - first, to) != k - first)
		goto out;
	smp_store_release(&r->tail, tail + k);
	smp_mb();
	if (READ_ONCE(r->head) - tail == CHAN_RING)
		chan_event(c);
	ret = k;
out:
	mutex_unlock(&c->rd);
	return ret;
}

static ssize_t chan_dev_write_iter(struct kiocb *iocb, struct iov_iter *from)
{
	struct file *f = iocb->ki_filp;
	struct chan *c = f->private_data;
	struct chan_ring *r = &c->in;
	size_t n = iov_iter_count(from);
	size_t done = 0;
	ssize_t ret = 0;

	ret = mutex_lock_interruptible(&c->wr);
	if (ret)
		return ret;
	while (done < n) {
		int tx = chan_tx(smp_load_acquire(&c->state), ST_DEV);
		u32 head = r->head, k, o, first;

		ret = -EPIPE;
		if (tx < 0)
			break;
		k = tx ? min_t(size_t, n - done, ring_room(r)) : 0;
		if (!k) {
			ret = -EAGAIN;
			if (f->f_flags & O_NONBLOCK)
				break;
			ret = wait_event_interruptible(c->wait, chan_dev_writable(c));
			if (ret)
				break;
			continue;
		}
		o = head & (CHAN_RING - 1);
		first = min(k, CHAN_RING - o);
		ret = -EFAULT;
		if (copy_from_iter(r->buf + o, first, from) != first ||
		    copy_from_iter(r->buf, k - first, from) != k - first)
			break;
		ret = chan_publish(c, r, ST_DEV, k);
		if (ret)
			break;
		done += k;
		smp_mb();
		if (READ_ONCE(r->tail) == head)
			chan_event(c);
	}
	mutex_unlock(&c->wr);
	return done ? (ssize_t)done : ret;
}

static __poll_t chan_dev_poll(struct file *f, poll_table *pt)
{
	struct chan *c = f->private_data;
	unsigned int state;
	__poll_t mask = 0;

	poll_wait(f, &c->wait, pt);
	smp_mb();
	state = smp_load_acquire(&c->state);
	if (ring_bytes(&c->out))
		mask |= EPOLLIN | EPOLLRDNORM;
	if (chan_tx(state, ST_DEV) > 0 && ring_room(&c->in))
		mask |= EPOLLOUT | EPOLLWRNORM;
	if (state & ST_DEV_HUP)
		mask |= EPOLLHUP;
	return mask;
}

static int chan_dev_open(struct inode *i, struct file *f)
{
	struct chan *c = container_of(f->private_data, struct chan, dev);
	int err = chan_end_open(c, ST_DEV, &c->out);

	if (err)
		return err;
	f->private_data = c;
	chan_event(c);
	return stream_open(i, f);
}

static int chan_dev_release(struct inode *i, struct file *f)
{
	struct chan *c = f->private_data;

	chan_end_close(c, ST_DEV);
	chan_event(c);
	return 0;
}

static const struct file_operations chan_fops = {
	.owner = THIS_MODULE,
	.open = chan_dev_open,
	.release = chan_dev_release,
	.read_iter = chan_dev_read_iter,
	.write_iter = chan_dev_write_iter,
	.poll = chan_dev_poll,
};

/* ---- the foreign kernel's side ---- */

static void chan_wake_body(void *p)
{
	struct chan *c = p;

	wake_up_interruptible(&c->wait);
}

static void chan_wake(struct chan *c)
{
	if (!wq_has_sleeper(&c->wait))
		return;
	if (irqs_disabled())
		fki_linux_runs_ext(chan_wake_body, c);
	else
		chan_wake_body(c);
}

static struct chan *dom_chan_get(struct fki_domain *dom, unsigned int chan)
{
	if (!dom)
		dom = fki_domain_default();
	if (!dom || !dom->chans || chan >= dom->chans->count)
		return NULL;
	return &dom->chans->chans[chan];
}

int fki_dom_chan_open(struct fki_domain *dom, unsigned int chan)
{
	struct chan *c = dom_chan_get(dom, chan);
	int err;

	if (!c)
		return -ENODEV;
	err = chan_end_open(c, ST_FOREIGN, &c->in);
	if (!err)
		chan_wake(c);
	return err;
}
EXPORT_SYMBOL(fki_dom_chan_open);

void fki_dom_chan_close(struct fki_domain *dom, unsigned int chan)
{
	struct chan *c = dom_chan_get(dom, chan);

	if (!c)
		return;
	chan_end_close(c, ST_FOREIGN);
	chan_wake(c);
}
EXPORT_SYMBOL(fki_dom_chan_close);

int fki_dom_chan_reopen(struct fki_domain *dom, unsigned int chan)
{
	struct chan *c = dom_chan_get(dom, chan);
	unsigned long flags;
	int err = -EBADF;

	if (!c)
		return -ENODEV;
	raw_spin_lock_irqsave(&c->lock, flags);
	if (c->state & ST_FOREIGN) {
		WRITE_ONCE(c->in.tail, c->in.head);
		smp_store_release(&c->state, chan_left(c->state, ST_FOREIGN));
		err = 0;
	}
	raw_spin_unlock_irqrestore(&c->lock, flags);
	if (!err)
		chan_wake(c);
	return err;
}
EXPORT_SYMBOL(fki_dom_chan_reopen);

long fki_dom_chan_read(struct fki_domain *dom, unsigned int chan, void *buf, unsigned long len)
{
	struct chan *c = dom_chan_get(dom, chan);
	struct chan_ring *r;
	u32 tail, k, o, first;

	if (!c)
		return -ENODEV;
	r = &c->in;
	tail = r->tail;
	if (!(smp_load_acquire(&c->state) & ST_FOREIGN))
		return -EBADF;
	k = min_t(unsigned long, len, ring_bytes(r));
	if (!k)
		return 0;
	o = tail & (CHAN_RING - 1);
	first = min(k, CHAN_RING - o);
	memcpy(buf, r->buf + o, first);
	memcpy(buf + first, r->buf, k - first);
	smp_store_release(&r->tail, tail + k);
	smp_mb();
	if (READ_ONCE(r->head) - tail == CHAN_RING)
		chan_wake(c);
	return k;
}
EXPORT_SYMBOL(fki_dom_chan_read);

long fki_dom_chan_write(struct fki_domain *dom, unsigned int chan, const void *buf, unsigned long len)
{
	struct chan *c = dom_chan_get(dom, chan);
	struct chan_ring *r;
	unsigned int state;
	u32 head, k, o, first;
	int err;

	if (!c)
		return -ENODEV;
	r = &c->out;
	state = smp_load_acquire(&c->state);
	head = r->head;
	if (!(state & ST_FOREIGN))
		return -EBADF;
	err = chan_tx(state, ST_FOREIGN);
	if (err < 0)
		return err;
	k = err ? min_t(unsigned long, len, ring_room(r)) : 0;
	if (!k)
		return 0;
	o = head & (CHAN_RING - 1);
	first = min(k, CHAN_RING - o);
	memcpy(r->buf + o, buf, first);
	memcpy(r->buf, buf + first, k - first);
	err = chan_publish(c, r, ST_FOREIGN, k);
	if (err)
		return err;
	smp_mb();
	if (READ_ONCE(r->tail) == head)
		chan_wake(c);
	return k;
}
EXPORT_SYMBOL(fki_dom_chan_write);

unsigned int fki_dom_chan_state(struct fki_domain *dom, unsigned int chan, unsigned long *in, unsigned long *out)
{
	struct chan *c = dom_chan_get(dom, chan);
	unsigned int state;

	*in = *out = 0;
	if (!c)
		return 0;
	state = smp_load_acquire(&c->state);
	if (!(state & ST_FOREIGN))
		return 0;
	*in = ring_bytes(&c->in);
	if (chan_tx(state, ST_FOREIGN) > 0)
		*out = ring_room(&c->out);
	return (state & ST_DEV ? FKI_CHAN_OPEN : 0) | (state & ST_FOREIGN_HUP ? FKI_CHAN_HUP : 0);
}
EXPORT_SYMBOL(fki_dom_chan_state);

/* Legacy wrappers operating on default domain */
int fki_chan_open(unsigned int chan) { return fki_dom_chan_open(NULL, chan); }
EXPORT_SYMBOL(fki_chan_open);
void fki_chan_close(unsigned int chan) { fki_dom_chan_close(NULL, chan); }
EXPORT_SYMBOL(fki_chan_close);
int fki_chan_reopen(unsigned int chan) { return fki_dom_chan_reopen(NULL, chan); }
EXPORT_SYMBOL(fki_chan_reopen);
long fki_chan_read(unsigned int chan, void *buf, unsigned long len) { return fki_dom_chan_read(NULL, chan, buf, len); }
EXPORT_SYMBOL(fki_chan_read);
long fki_chan_write(unsigned int chan, const void *buf, unsigned long len) { return fki_dom_chan_write(NULL, chan, buf, len); }
EXPORT_SYMBOL(fki_chan_write);
unsigned int fki_chan_state(unsigned int chan, unsigned long *in, unsigned long *out) { return fki_dom_chan_state(NULL, chan, in, out); }
EXPORT_SYMBOL(fki_chan_state);

/* ---- per-domain lifecycle ---- */

void fki_chans_destroy(struct fki_chan_set *cs)
{
	unsigned int i;

	if (!cs)
		return;
	for (i = 0; i < cs->count; i++) {
		struct chan *c = &cs->chans[i];

		if (c->dev.this_device)
			misc_deregister(&c->dev);
		c->dev.this_device = NULL;
		vfree(c->in.buf);
		vfree(c->out.buf);
		c->in.buf = c->out.buf = NULL;
	}
	kfree(cs);
}

struct fki_chan_set *fki_chans_create(struct fki_domain *dom, const char *prefix, unsigned int count)
{
	struct fki_chan_set *cs;
	unsigned int i;
	int err;

	if (!count)
		return NULL;
	if (count > FKI_CHANNELS)
		return ERR_PTR(-EINVAL);
	cs = kzalloc(struct_size(cs, chans, count), GFP_KERNEL);
	if (!cs)
		return ERR_PTR(-ENOMEM);
	cs->count = count;
	for (i = 0; i < count; i++) {
		struct chan *c = &cs->chans[i];

		c->dom = dom;
		c->idx = i;
		raw_spin_lock_init(&c->lock);
		init_waitqueue_head(&c->wait);
		mutex_init(&c->rd);
		mutex_init(&c->wr);
		c->in.buf = vzalloc(CHAN_RING);
		c->out.buf = vzalloc(CHAN_RING);
		err = -ENOMEM;
		if (!c->in.buf || !c->out.buf)
			goto fail;
		snprintf(c->name, sizeof(c->name), "%s-chan%u", prefix, i);
		c->dev.minor = MISC_DYNAMIC_MINOR;
		c->dev.name = c->name;
		c->dev.fops = &chan_fops;
		c->dev.mode = 0600;
		err = misc_register(&c->dev);
		if (err) {
			c->dev.this_device = NULL;
			goto fail;
		}
	}
	return cs;
fail:
	fki_chans_destroy(cs);
	return ERR_PTR(err);
}
