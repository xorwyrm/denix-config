// SPDX-License-Identifier: GPL-2.0-only
/*
 * Foreign kernel interface, version 5 (multi-domain architecture-independent core).
 * See fki.h.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/etherdevice.h>
#include <linux/firmware.h>
#include <linux/fs.h>
#include <linux/hardirq.h>
#include <linux/hrtimer.h>
#include <linux/irqflags.h>
#include <linux/kthread.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/preempt.h>
#include <linux/printk.h>
#include <linux/random.h>
#include <linux/sched.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/smp.h>
#include <linux/timekeeping.h>

static DEFINE_MUTEX(fki_domains_lock);
static LIST_HEAD(fki_domains);
static struct fki_domain *fki_default_dom;

int fki_version(void)
{
	return FKI_VERSION;
}
EXPORT_SYMBOL(fki_version);

struct fki_log_args {
	const char *s;
	unsigned long len;
	int alert;
};

static void fki_linux_runs(void (*fn)(void *), void *arg);

static void fki_log_body(void *p)
{
	struct fki_log_args *a = p;

	local_irq_enable();
	if (a->alert)
		pr_alert("fki: %.*s\n", (int)a->len, a->s);
	else
		pr_info("fki: %.*s\n", (int)a->len, a->s);
	local_irq_disable();
}

void fki_log(const char *s, unsigned long len)
{
	if (!in_interrupt() && irqs_disabled()) {
		struct fki_log_args a = { s, len, 0 };

		fki_linux_runs(fki_log_body, &a);
		return;
	}
	pr_info("fki: %.*s\n", (int)len, s);
}
EXPORT_SYMBOL(fki_log);

void fki_log_alert(const char *s, unsigned long len)
{
	if (!in_interrupt() && irqs_disabled()) {
		struct fki_log_args a = { s, len, 1 };

		fki_linux_runs(fki_log_body, &a);
		return;
	}
	pr_alert("fki: %.*s\n", (int)len, s);
}
EXPORT_SYMBOL(fki_log_alert);

int fki_blob_get(const char *name, const void **data, unsigned long *size, void **handle)
{
	const struct firmware *fw;
	int err = request_firmware(&fw, name, NULL);

	if (err)
		return err;
	*data = fw->data;
	*size = fw->size;
	*handle = (void *)fw;
	return 0;
}
EXPORT_SYMBOL(fki_blob_get);

void fki_blob_put(void *handle)
{
	release_firmware(handle);
}
EXPORT_SYMBOL(fki_blob_put);

void fki_random(void *buf, unsigned long len)
{
	get_random_bytes(buf, len);
}
EXPORT_SYMBOL(fki_random);

int fki_random_wait(void)
{
	return wait_for_random_bytes();
}
EXPORT_SYMBOL(fki_random_wait);

static int cpu_list[NR_CPUS];
static int cpu_list_n;
module_param_array(cpu_list, int, &cpu_list_n, 0444);

int fki_cpu_map(int cpu)
{
	if (!cpu_list_n)
		return cpu;
	return cpu >= 0 && cpu < cpu_list_n ? cpu_list[cpu] : -1;
}

int fki_dom_cpu_map(struct fki_domain *dom, int cpu)
{
	if (!dom)
		dom = fki_default_dom;
	if (dom && dom->num_cpus > 0)
		return cpu >= 0 && cpu < dom->num_cpus ? dom->cpu_map[cpu] : -1;
	return fki_cpu_map(cpu);
}

struct fki_domain *fki_domain_default(void)
{
	return fki_default_dom;
}
EXPORT_SYMBOL(fki_domain_default);

int fki_dom_bind_cpu(struct fki_domain *dom, int cpu)
{
	cpu = fki_dom_cpu_map(dom, cpu);
	if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_online(cpu))
		return -EINVAL;
	return set_cpus_allowed_ptr(current, cpumask_of(cpu));
}
EXPORT_SYMBOL(fki_dom_bind_cpu);

int fki_bind_cpu(int cpu)
{
	return fki_dom_bind_cpu(NULL, cpu);
}
EXPORT_SYMBOL(fki_bind_cpu);

int fki_dom_num_cpus(struct fki_domain *dom)
{
	if (!dom)
		dom = fki_default_dom;
	if (dom && dom->num_cpus > 0)
		return dom->num_cpus;
	return cpu_list_n ? cpu_list_n : num_online_cpus();
}
EXPORT_SYMBOL(fki_dom_num_cpus);

int fki_num_cpus(void)
{
	return fki_dom_num_cpus(NULL);
}
EXPORT_SYMBOL(fki_num_cpus);

int fki_dom_cpu_mpidr(struct fki_domain *dom, int cpu, fki_u64 *mpidr)
{
	int phys = fki_dom_cpu_map(dom, cpu);

	if (phys < 0 || phys >= nr_cpu_ids || !cpu_online(phys))
		return -EINVAL;
	return fki_arch_cpu_mpidr(phys, mpidr);
}
EXPORT_SYMBOL(fki_dom_cpu_mpidr);

int fki_cpu_mpidr(int cpu, fki_u64 *mpidr)
{
	return fki_dom_cpu_mpidr(NULL, cpu, mpidr);
}
EXPORT_SYMBOL(fki_cpu_mpidr);

void *fki_dom_thread_start(struct fki_domain *dom, int (*fn)(void *), void *arg, int cpu, const char *name)
{
	struct task_struct *t;

	cpu = fki_dom_cpu_map(dom, cpu);
	if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_online(cpu))
		return NULL;
	t = kthread_create(fn, arg, "%s", name);
	if (IS_ERR(t))
		return NULL;
	kthread_bind(t, cpu);
	get_task_struct(t);
	wake_up_process(t);
	return t;
}
EXPORT_SYMBOL(fki_dom_thread_start);

void *fki_thread_start(int (*fn)(void *), void *arg, int cpu, const char *name)
{
	return fki_dom_thread_start(NULL, fn, arg, cpu, name);
}
EXPORT_SYMBOL(fki_thread_start);

void fki_thread_stop(void *thread)
{
	if (thread) {
		kthread_stop(thread);
		put_task_struct(thread);
	}
}
EXPORT_SYMBOL(fki_thread_stop);

int fki_thread_should_stop(void)
{
	return kthread_should_stop();
}
EXPORT_SYMBOL(fki_thread_should_stop);

void fki_thread_wait(const volatile unsigned long *flag)
{
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (READ_ONCE(*flag) || kthread_should_stop())
			break;
		schedule();
	}
	__set_current_state(TASK_RUNNING);
}
EXPORT_SYMBOL(fki_thread_wait);

void fki_thread_wake(void *thread)
{
	if (thread)
		wake_up_process(thread);
}
EXPORT_SYMBOL(fki_thread_wake);

void fki_msleep(unsigned int ms)
{
	unsigned long t = msecs_to_jiffies(ms) + 1;

	while (t)
		t = schedule_timeout_idle(t);
}
EXPORT_SYMBOL(fki_msleep);

/* ---- running Linux from inside fki_enter() ---- */

struct fki_runs {
	void (*fn)(void *);
	void *arg;
};

static void fki_runs_then_forget(void *p)
{
	struct fki_runs *r = p;

	r->fn(r->arg);
	local_irq_enable();
	fki_fpsimd_forget();
	local_irq_disable();
	fki_arch_leave_mm();
}

static void fki_linux_runs(void (*fn)(void *), void *arg)
{
	struct fki_runs r = { fn, arg };

	fki_arch_linux_runs(fki_runs_then_forget, &r);
}

void fki_linux_runs_ext(void (*fn)(void *), void *arg)
{
	fki_linux_runs(fn, arg);
}
EXPORT_SYMBOL(fki_linux_runs_ext);

struct fki_sleep_args {
	void (*fn)(void *);
	void *arg;
};

static void fki_sleepable_body(void *p)
{
	struct fki_sleep_args *a = p;

	local_irq_enable();
	preempt_enable();
	a->fn(a->arg);
	preempt_disable();
	local_irq_disable();
}

void fki_sleepable_run(void (*fn)(void *), void *arg)
{
	if (!in_interrupt() && irqs_disabled()) {
		struct fki_sleep_args a = { fn, arg };
		fki_linux_runs(fki_sleepable_body, &a);
	} else {
		fn(arg);
	}
}
EXPORT_SYMBOL(fki_sleepable_run);

void *fki_mutex_create(void)
{
	struct mutex *m = kmalloc(sizeof(*m), GFP_KERNEL);
	if (m)
		mutex_init(m);
	return m;
}
EXPORT_SYMBOL(fki_mutex_create);

void fki_mutex_destroy(void *mtx)
{
	if (mtx) {
		mutex_destroy((struct mutex *)mtx);
		kfree(mtx);
	}
}
EXPORT_SYMBOL(fki_mutex_destroy);

void fki_mutex_lock(void *mtx)
{
	if (mtx)
		mutex_lock((struct mutex *)mtx);
}
EXPORT_SYMBOL(fki_mutex_lock);

void fki_mutex_unlock(void *mtx)
{
	if (mtx)
		mutex_unlock((struct mutex *)mtx);
}
EXPORT_SYMBOL(fki_mutex_unlock);

struct fki_idle_args {
	struct fki_domain *dom;
	fki_u64 ns;
	const volatile unsigned int *wake;
};

static void fki_idle_body(void *p)
{
	struct fki_idle_args *a = p;
	struct fki_domain *dom = a->dom;
	ktime_t t = ns_to_ktime(a->ns);
	int cpu;

	local_irq_enable();
	preempt_enable();
	set_current_state(TASK_IDLE);
	cpu = smp_processor_id();
	WRITE_ONCE(dom->idle_task[cpu], current);
	smp_mb();
	if ((!a->wake || !READ_ONCE(*a->wake)) &&
	    !(cpu == fki_dom_cpu_map(dom, 0) && atomic_read(&dom->event_bits)))
		schedule_hrtimeout_range(&t, 50000, HRTIMER_MODE_REL);
	__set_current_state(TASK_RUNNING);
	WRITE_ONCE(dom->idle_task[cpu], NULL);
	preempt_disable();
	local_irq_disable();
}

static void fki_yield_body(void *p)
{
	local_irq_enable();
	preempt_enable();
	cond_resched();
	preempt_disable();
	local_irq_disable();
}

void fki_dom_idle_until(struct fki_domain *dom, fki_u64 counter_deadline, fki_u64 max_ns, const volatile unsigned int *wake)
{
	u64 now = fki_counter(), freq = fki_counter_frequency(), ns;
	struct fki_idle_args a;

	if (!dom)
		dom = fki_default_dom;
	if (!dom || counter_deadline <= now) {
		fki_linux_runs(fki_yield_body, NULL);
		return;
	}
	ns = div64_u64((counter_deadline - now) * 1000000ULL, freq) * 1000ULL;
	if (ns > max_ns)
		ns = max_ns;
	a.dom = dom;
	a.ns = ns;
	a.wake = wake;
	fki_linux_runs(fki_idle_body, &a);
}
EXPORT_SYMBOL(fki_dom_idle_until);

void fki_idle_until(fki_u64 counter_deadline, fki_u64 max_ns, const volatile unsigned int *wake)
{
	fki_dom_idle_until(NULL, counter_deadline, max_ns, wake);
}
EXPORT_SYMBOL(fki_idle_until);

void fki_yield(void)
{
	fki_linux_runs(fki_yield_body, NULL);
}
EXPORT_SYMBOL(fki_yield);

static atomic_t fki_kick_claimed[NR_CPUS];
static void fki_kick_fn(void *unused) { atomic_set_release(&fki_kick_claimed[smp_processor_id()], 0); }
static DEFINE_PER_CPU(call_single_data_t, fki_kick_csd);

void fki_dom_kick_cpu(struct fki_domain *dom, int cpu)
{
	struct task_struct *t;

	if (!dom)
		dom = fki_default_dom;
	if (!dom)
		return;
	cpu = fki_dom_cpu_map(dom, cpu);
	if (cpu < 0 || cpu >= nr_cpu_ids)
		return;
	smp_mb();
	t = READ_ONCE(dom->idle_task[cpu]);
	if (t)
		wake_up_process(t);
	else if (cpu != smp_processor_id() && atomic_cmpxchg_acquire(&fki_kick_claimed[cpu], 0, 1) == 0) {
		if (smp_call_function_single_async(cpu, per_cpu_ptr(&fki_kick_csd, cpu)))
			atomic_set_release(&fki_kick_claimed[cpu], 0);
	}
}
EXPORT_SYMBOL(fki_dom_kick_cpu);

void fki_kick_cpu(int cpu)
{
	fki_dom_kick_cpu(NULL, cpu);
}
EXPORT_SYMBOL(fki_kick_cpu);

/* ---- host events ---- */

void fki_dom_event_raise(struct fki_domain *dom, unsigned int events)
{
	if (!dom)
		dom = fki_default_dom;
	if (!dom)
		return;
	atomic_or(events, &dom->event_bits);
	preempt_disable();
	fki_dom_kick_cpu(dom, 0);
	preempt_enable();
}

void fki_event_raise(unsigned int events)
{
	fki_dom_event_raise(NULL, events);
}

unsigned int fki_dom_events(struct fki_domain *dom)
{
	if (!dom)
		dom = fki_default_dom;
	if (!dom)
		return 0;
	return atomic_read(&dom->event_bits) ? atomic_xchg(&dom->event_bits, 0) : 0;
}
EXPORT_SYMBOL(fki_dom_events);

unsigned int fki_events(void)
{
	return fki_dom_events(NULL);
}
EXPORT_SYMBOL(fki_events);

void fki_realtime(fki_u64 *sec, fki_u64 *nsec)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	*sec = ts.tv_sec;
	*nsec = ts.tv_nsec;
}
EXPORT_SYMBOL(fki_realtime);

/* ---- per-domain virtual Ethernet link ---- */

#define FKI_NET_QLEN 1024

struct fki_net_priv {
	struct fki_domain *dom;
};

static netdev_tx_t fki_net_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct fki_net_priv *priv = netdev_priv(dev);
	struct fki_domain *dom = priv->dom;
	int first = fki_dom_cpu_map(dom, 0);
	struct task_struct *t;

	if (skb_queue_len(&dom->net_rxq) >= FKI_NET_QLEN) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}
	dev->stats.tx_packets++;
	dev->stats.tx_bytes += skb->len;
	skb_queue_tail(&dom->net_rxq, skb);
	t = first >= 0 && first < nr_cpu_ids ? READ_ONCE(dom->idle_task[first]) : NULL;
	if (t)
		wake_up_process(t);
	return NETDEV_TX_OK;
}

static int fki_net_up(struct net_device *dev) { netif_start_queue(dev); return 0; }
static int fki_net_down(struct net_device *dev) { netif_stop_queue(dev); return 0; }

static const struct net_device_ops fki_net_ops = {
	.ndo_open = fki_net_up,
	.ndo_stop = fki_net_down,
	.ndo_start_xmit = fki_net_xmit,
	.ndo_set_mac_address = eth_mac_addr,
	.ndo_validate_addr = eth_validate_addr,
};

int fki_net_create(struct fki_domain *dom, const char *ifname)
{
	struct net_device *dev;
	struct fki_net_priv *priv;
	int err;

	if (!dom)
		dom = fki_default_dom;
	if (!dom)
		return -EINVAL;
	if (dom->netdev)
		return -EBUSY;
	dev = alloc_etherdev(sizeof(*priv));
	if (!dev)
		return -ENOMEM;
	priv = netdev_priv(dev);
	priv->dom = dom;
	if (ifname && ifname[0])
		strscpy(dev->name, ifname, IFNAMSIZ);
	else
		snprintf(dev->name, IFNAMSIZ, "%s0", dom->name);
	dev->netdev_ops = &fki_net_ops;
	eth_hw_addr_random(dev);
	dev->min_mtu = 68;
	dev->max_mtu = ETH_DATA_LEN;
	err = register_netdev(dev);
	if (err) {
		free_netdev(dev);
		return err;
	}
	dom->netdev = dev;
	return 0;
}
EXPORT_SYMBOL(fki_net_create);

void fki_net_destroy(struct fki_domain *dom)
{
	if (!dom)
		dom = fki_default_dom;
	if (!dom)
		return;
	if (dom->netdev) {
		unregister_netdev(dom->netdev);
		free_netdev(dom->netdev);
		dom->netdev = NULL;
	}
	skb_queue_purge(&dom->net_rxq);
}
EXPORT_SYMBOL(fki_net_destroy);

struct fki_net_io {
	struct fki_domain *dom;
	const void *in;
	void *out;
	unsigned long len;
	long result;
};

static void fki_net_send_body(void *p)
{
	struct fki_net_io *io = p;
	struct net_device *dev = io->dom ? io->dom->netdev : NULL;
	struct sk_buff *skb;

	io->result = -ENODEV;
	if (!dev || io->len < ETH_HLEN || io->len > ETH_FRAME_LEN + 4)
		return;
	skb = netdev_alloc_skb(dev, io->len + NET_IP_ALIGN);
	if (!skb) {
		dev->stats.rx_dropped++;
		io->result = -ENOMEM;
		return;
	}
	skb_reserve(skb, NET_IP_ALIGN);
	skb_put_data(skb, io->in, io->len);
	skb->protocol = eth_type_trans(skb, dev);
	dev->stats.rx_packets++;
	dev->stats.rx_bytes += io->len;
	local_irq_enable();
	netif_rx(skb);
	local_irq_disable();
	io->result = io->len;
}

long fki_dom_net_send(struct fki_domain *dom, const void *frame, unsigned long len)
{
	struct fki_net_io io = { .dom = dom ? dom : fki_default_dom, .in = frame, .len = len };

	fki_linux_runs(fki_net_send_body, &io);
	return io.result;
}
EXPORT_SYMBOL(fki_dom_net_send);

long fki_net_send(const void *frame, unsigned long len)
{
	return fki_dom_net_send(NULL, frame, len);
}
EXPORT_SYMBOL(fki_net_send);

static void fki_net_recv_body(void *p)
{
	struct fki_net_io *io = p;
	struct sk_buff *skb;

	io->result = 0;
	if (!io->dom)
		return;
	skb = skb_dequeue(&io->dom->net_rxq);
	if (!skb)
		return;
	if (skb->len > io->len) {
		io->result = -EMSGSIZE;
	} else if (skb_copy_bits(skb, 0, io->out, skb->len) == 0) {
		io->result = skb->len;
	} else {
		io->result = -EIO;
	}
	dev_consume_skb_any(skb);
}

long fki_dom_net_recv(struct fki_domain *dom, void *buf, unsigned long len)
{
	struct fki_net_io io = { .dom = dom ? dom : fki_default_dom, .out = buf, .len = len };

	fki_linux_runs(fki_net_recv_body, &io);
	return io.result;
}
EXPORT_SYMBOL(fki_dom_net_recv);

long fki_net_recv(void *buf, unsigned long len)
{
	return fki_dom_net_recv(NULL, buf, len);
}
EXPORT_SYMBOL(fki_net_recv);

long fki_dom_net_pending(struct fki_domain *dom)
{
	if (!dom)
		dom = fki_default_dom;
	if (!dom)
		return 0;
	return skb_queue_len(&dom->net_rxq);
}
EXPORT_SYMBOL(fki_dom_net_pending);

long fki_net_pending(void)
{
	return fki_dom_net_pending(NULL);
}
EXPORT_SYMBOL(fki_net_pending);

/* ---- per-domain faults ---- */

int fki_dom_fault_register(struct fki_domain *dom, unsigned long lo, unsigned long hi,
			   int (*handler)(unsigned long far, unsigned long esr, void *regs))
{
	if (!dom)
		dom = fki_default_dom;
	return fki_arch_fault_register(dom, lo, hi, handler);
}
EXPORT_SYMBOL(fki_dom_fault_register);

void fki_dom_fault_unregister(struct fki_domain *dom)
{
	if (!dom)
		dom = fki_default_dom;
	fki_arch_fault_unregister(dom);
}
EXPORT_SYMBOL(fki_dom_fault_unregister);

int fki_fault_register(unsigned long lo, unsigned long hi,
		       int (*handler)(unsigned long far, unsigned long esr, void *regs))
{
	return fki_dom_fault_register(NULL, lo, hi, handler);
}
EXPORT_SYMBOL(fki_fault_register);

void fki_fault_unregister(void)
{
	fki_dom_fault_unregister(NULL);
}
EXPORT_SYMBOL(fki_fault_unregister);

/* ---- domain lifecycle ---- */

static void fki_domain_free_locked(struct fki_domain *dom)
{
	fki_arch_fault_unregister(dom);
	fki_dom_fb_unregister(dom);
	fki_dom_input_unregister(dom);
	if (dom->hc) {
		fki_hc_destroy(dom->hc);
		dom->hc = NULL;
	}
	if (dom->chans) {
		fki_chans_destroy(dom->chans);
		dom->chans = NULL;
	}
	fki_net_destroy(dom);
	list_del(&dom->link);
	kfree(dom);
}

struct fki_domain *fki_domain_create(const struct fki_domain_cfg *cfg)
{
	struct fki_domain *dom, *it;
	char prefix[24], hcname[32];
	int i, err;

	if (!cfg || !cfg->name || !cfg->name[0] || strlen(cfg->name) > 12)
		return ERR_PTR(-EINVAL);
	if (cfg->num_cpus < 0 || cfg->num_cpus > NR_CPUS)
		return ERR_PTR(-EINVAL);
	if (cfg->num_chans > FKI_CHANNELS)
		return ERR_PTR(-EINVAL);

	dom = kzalloc(sizeof(*dom), GFP_KERNEL);
	if (!dom)
		return ERR_PTR(-ENOMEM);
	strscpy(dom->name, cfg->name, sizeof(dom->name));
	skb_queue_head_init(&dom->net_rxq);
	INIT_LIST_HEAD(&dom->link);

	if (cfg->cpus && cfg->num_cpus > 0) {
		dom->num_cpus = cfg->num_cpus;
		for (i = 0; i < cfg->num_cpus; i++)
			dom->cpu_map[i] = cfg->cpus[i];
	}

	mutex_lock(&fki_domains_lock);
	list_for_each_entry(it, &fki_domains, link) {
		if (!strcmp(it->name, dom->name)) {
			mutex_unlock(&fki_domains_lock);
			kfree(dom);
			return ERR_PTR(-EEXIST);
		}
	}

	if (cfg->num_chans > 0) {
		snprintf(prefix, sizeof(prefix), "fki-%s", dom->name);
		dom->chans = fki_chans_create(dom, prefix, cfg->num_chans);
		if (IS_ERR(dom->chans)) {
			err = PTR_ERR(dom->chans);
			dom->chans = NULL;
			goto fail;
		}
	}
	if (cfg->enable_hostcall) {
		snprintf(hcname, sizeof(hcname), "fki-%s-hostcall", dom->name);
		dom->hc = fki_hc_create(dom, hcname);
		if (IS_ERR(dom->hc)) {
			err = PTR_ERR(dom->hc);
			dom->hc = NULL;
			goto fail;
		}
	}
	if (cfg->enable_net) {
		err = fki_net_create(dom, NULL);
		if (err)
			goto fail;
	}

	list_add_tail(&dom->link, &fki_domains);
	mutex_unlock(&fki_domains_lock);
	pr_info("fki: domain '%s' created (chans=%u net=%d hostcall=%d)\n",
		dom->name, cfg->num_chans, cfg->enable_net ? 1 : 0, cfg->enable_hostcall ? 1 : 0);
	return dom;

fail:
	if (dom->hc)
		fki_hc_destroy(dom->hc);
	if (dom->chans)
		fki_chans_destroy(dom->chans);
	fki_net_destroy(dom);
	mutex_unlock(&fki_domains_lock);
	kfree(dom);
	return ERR_PTR(err);
}
EXPORT_SYMBOL(fki_domain_create);

void fki_domain_destroy(struct fki_domain *dom)
{
	if (!dom || dom->is_default)
		return;
	mutex_lock(&fki_domains_lock);
	pr_info("fki: domain '%s' destroyed\n", dom->name);
	fki_domain_free_locked(dom);
	mutex_unlock(&fki_domains_lock);
}
EXPORT_SYMBOL(fki_domain_destroy);

/* ---- host file backing store ---- */

void *fki_file_open(const char *path, int writable, fki_u64 *size)
{
	struct file *f = filp_open(path, (writable ? O_RDWR : O_RDONLY) | O_LARGEFILE, 0);

	if (IS_ERR(f))
		return NULL;
	if (size)
		*size = i_size_read(f->f_mapping->host);
	return f;
}
EXPORT_SYMBOL(fki_file_open);

#define FKI_FILE_CHUNK (256UL << 10)

static long fki_file_rw_body(void *file, int write, void *buf, unsigned long len, fki_u64 off);
struct fki_file_args { void *file; int write; void *buf; unsigned long len; fki_u64 off; long ret; };
static void fki_file_rw_thunk(void *p)
{
	struct fki_file_args *a = p;
	a->ret = fki_file_rw_body(a->file, a->write, a->buf, a->len, a->off);
}

long fki_file_rw(void *file, int write, void *buf, unsigned long len, fki_u64 off)
{
	struct fki_file_args a = { file, write, buf, len, off, -EIO };

	if (!file || (write && !(((struct file *)file)->f_mode & FMODE_WRITE)))
		return -EBADF;
	fki_linux_runs(fki_file_rw_thunk, &a);
	return a.ret;
}
EXPORT_SYMBOL(fki_file_rw);

static long fki_file_rw_body(void *file, int write, void *buf, unsigned long len, fki_u64 off)
{
	struct file *f = file;
	unsigned long done = 0;
	long ret = 0;
	void *bounce;

	local_irq_enable();
	preempt_enable();
	bounce = kvmalloc(min(len, FKI_FILE_CHUNK), GFP_KERNEL);
	if (!bounce)
		ret = -ENOMEM;
	while (bounce && done < len) {
		unsigned long n = min(len - done, FKI_FILE_CHUNK);
		loff_t pos = off + done;
		ssize_t r;

		if (write) {
			preempt_disable(); local_irq_disable();
			memcpy(bounce, (char *)buf + done, n);
			local_irq_enable(); preempt_enable();
			r = kernel_write(f, bounce, n, &pos);
		} else {
			r = kernel_read(f, bounce, n, &pos);
			if (r > 0) {
				preempt_disable(); local_irq_disable();
				memcpy((char *)buf + done, bounce, r);
				local_irq_enable(); preempt_enable();
			}
		}
		if (r < 0) {
			ret = r;
			break;
		}
		done += r;
		if ((unsigned long)r < n)
			break;
	}
	kvfree(bounce);
	preempt_disable();
	local_irq_disable();
	return ret < 0 && !done ? ret : (long)done;
}

static void fki_file_sync_thunk(void *p)
{
	struct fki_file_args *a = p;
	struct file *f = a->file;
	long ret;

	local_irq_enable();
	preempt_enable();
	ret = vfs_fsync(f, 0);
	preempt_disable();
	local_irq_disable();
	a->ret = ret;
}

long fki_file_sync(void *file)
{
	struct fki_file_args a = { .file = file, .ret = -EIO };

	if (!file)
		return -EBADF;
	fki_linux_runs(fki_file_sync_thunk, &a);
	return a.ret;
}
EXPORT_SYMBOL(fki_file_sync);

long fki_file_pwrite(void *file, const void *buf, unsigned long len, fki_u64 off)
{
	loff_t pos = off;

	if (!file || !(((struct file *)file)->f_mode & FMODE_WRITE))
		return -EBADF;
	return kernel_write(file, buf, len, &pos);
}
EXPORT_SYMBOL(fki_file_pwrite);

void fki_file_close(void *file)
{
	if (file)
		filp_close(file, NULL);
}
EXPORT_SYMBOL(fki_file_close);

/* ---- module init / exit ---- */

static int __init fki_init(void)
{
	struct fki_domain *dom;
	int err, cpu;

	for_each_possible_cpu(cpu)
		INIT_CSD(per_cpu_ptr(&fki_kick_csd, cpu), fki_kick_fn, NULL);
	err = fki_arch_init();
	if (err)
		return err;
	fki_ivshmem_init();

	dom = kzalloc(sizeof(*dom), GFP_KERNEL);
	if (!dom) {
		fki_arch_exit();
		return -ENOMEM;
	}
	strscpy(dom->name, "xnu", sizeof(dom->name));
	dom->is_default = true;
	skb_queue_head_init(&dom->net_rxq);
	INIT_LIST_HEAD(&dom->link);

	dom->chans = fki_chans_create(dom, "xnu", FKI_CHANNELS);
	if (IS_ERR(dom->chans)) {
		err = PTR_ERR(dom->chans);
		pr_err("fki: no byte channels (%d)\n", err);
		kfree(dom);
		fki_arch_exit();
		return err;
	}
	dom->hc = fki_hc_create(dom, "xnu-hostcall");
	if (IS_ERR(dom->hc)) {
		pr_warn("fki: no /dev/xnu-hostcall (%ld)\n", PTR_ERR(dom->hc));
		dom->hc = NULL;
	}
	err = fki_net_create(dom, "xnu0");
	if (err)
		pr_warn("fki: no xnu0 link (%d)\n", err);

	mutex_lock(&fki_domains_lock);
	fki_default_dom = dom;
	list_add_tail(&dom->link, &fki_domains);
	mutex_unlock(&fki_domains_lock);
	return 0;
}

static void __exit fki_exit(void)
{
	struct fki_domain *dom, *tmp;

	mutex_lock(&fki_domains_lock);
	list_for_each_entry_safe(dom, tmp, &fki_domains, link)
		fki_domain_free_locked(dom);
	fki_default_dom = NULL;
	mutex_unlock(&fki_domains_lock);
	fki_ivshmem_exit();
	fki_arch_exit();
}
module_init(fki_init);
module_exit(fki_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Foreign kernel interface v5 (multi-domain)");
