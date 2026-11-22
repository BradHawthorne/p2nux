// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * wlan0 and /dev/c6ctl: the Fruit Jam's ESP32-C6, running c6-nic, as a frame NIC to Linux's own stack. The C6 is
 * the station (it scans, joins and keeps the link); Linux sees Ethernet frames on wlan0 and owns everything above
 * them (ARP, IP, DHCP by a user program). /dev/c6ctl carries c6-nic's commands to it and its replies and events back,
 * one per read() or write(), untouched; only the link events are read here, to move wlan0's carrier.
 *
 * At boot the driver looks for c6-nic on the link for up to five seconds (the C6 may still be booting) and registers
 * wlan0, with the C6's MAC address, and /dev/c6ctl when it answers. A C6 running other firmware is left alone after
 * that look: nothing is registered.
 *
 * The link runs while anyone uses it, wlan0 up or /dev/c6ctl open, and is closed when the last user goes: an idle
 * board drives no SPI. One thread owns the link. Each turn, under the link lock, it sends what waits (a command
 * first, then wlan0's frames) for as many receive buffers as the C6's counters say are armed, then reads every frame
 * the counters say is queued, the registers again before each. With nothing to move it sleeps up to a millisecond.
 */
#define pr_fmt(fmt) "fruitjam-c6: " fmt

#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/kthread.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/poll.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#include "fruitjam_c6.h"

#define C6NIC_TXQ_MAX		32	/* wlan0's frames waiting before its queue stops */
#define C6NIC_CTL_ITEMS		32	/* replies and events kept for readers */
#define C6NIC_CTL_BYTES		(1 + 64)	/* the type byte, then a reply or event (c6-nic keeps them small) */
#define C6NIC_CMD_BYTES		128
#define C6NIC_FIND_TRIES	25
#define C6NIC_FIND_MS		200

struct c6nic_ctl {
	u8 len;
	u8 b[C6NIC_CTL_BYTES];
};

static struct c6nic {
	struct net_device *ndev;
	struct task_struct *thread;
	struct sk_buff_head txq;
	wait_queue_head_t wake, readers;
	spinlock_t ctl_lock;
	struct c6nic_ctl in[C6NIC_CTL_ITEMS];	/* to readers: a ring, the oldest lost when they fall behind */
	unsigned int in_head, in_count, ctl_lost;
	struct mutex cmd_lock;			/* one writer at a time */
	u8 cmd[C6NIC_CMD_BYTES];		/* one command waiting to go */
	unsigned int cmd_len;
	struct mutex link_lock;			/* the wires: one transaction at a time */
	struct mutex users_lock;
	unsigned int users;
	bool running;
	u8 *buf;
	struct delayed_work find;
	unsigned int find_tries;
	u32 errors;
	int last_ret;
} nic;

/*
 * The command handoff: c6ctl_write() fills nic.cmd and then publishes its length with a release; the link thread
 * reads the length with an acquire before it reads nic.cmd, and publishes 0 once the frame is built from it, so the
 * buffer is never written while a frame is being built from it.
 */
static unsigned int cmd_pending(void)
{
	return smp_load_acquire(&nic.cmd_len);	/* pairs with cmd_publish(): nic.cmd is whole once this is seen */
}

static void cmd_publish(unsigned int len)
{
	smp_store_release(&nic.cmd_len, len);	/* pairs with cmd_pending(): nic.cmd written before its length */
}

/* a reply or event for /dev/c6ctl's readers */
static void ctl_push(u8 type, const u8 *p, unsigned int n)
{
	struct c6nic_ctl *c;
	unsigned long flags;

	if (n + 1 > C6NIC_CTL_BYTES)
		return;
	spin_lock_irqsave(&nic.ctl_lock, flags);
	if (nic.in_count == C6NIC_CTL_ITEMS) {
		nic.in_head = (nic.in_head + 1) % C6NIC_CTL_ITEMS;
		nic.in_count--;
		nic.ctl_lost++;
	}
	c = &nic.in[(nic.in_head + nic.in_count++) % C6NIC_CTL_ITEMS];
	c->b[0] = type;
	memcpy(c->b + 1, p, n);
	c->len = (u8)(n + 1);
	spin_unlock_irqrestore(&nic.ctl_lock, flags);
	wake_up_interruptible(&nic.readers);
}

/* a frame from the C6, DATA to the stack and REPLY and EVENT to the readers (the link events move the carrier) */
static void deliver(const struct fj_nic_frame *f)
{
	struct sk_buff *skb;

	if (f->type == FJ_NIC_DATA) {
		if (f->len < ETH_HLEN) {
			nic.ndev->stats.rx_length_errors++;
			return;
		}
		skb = netdev_alloc_skb_ip_align(nic.ndev, f->len);
		if (!skb) {
			nic.ndev->stats.rx_dropped++;
			return;
		}
		skb_put_data(skb, f->payload, f->len);
		skb->protocol = eth_type_trans(skb, nic.ndev);
		nic.ndev->stats.rx_packets++;
		nic.ndev->stats.rx_bytes += f->len;
		netif_rx(skb);
	} else if (f->type == FJ_NIC_REPLY || f->type == FJ_NIC_EVENT) {
		if (f->type == FJ_NIC_EVENT && f->len && f->payload[0] == FJ_NIC_EV_LINK_UP)
			netif_carrier_on(nic.ndev);
		else if (f->type == FJ_NIC_EVENT && f->len && f->payload[0] == FJ_NIC_EV_LINK_DOWN)
			netif_carrier_off(nic.ndev);
		ctl_push(f->type, f->payload, f->len);
	} else {
		nic.ndev->stats.rx_frame_errors++;
	}
}

/* one turn of the link, under the link lock: send while buffers wait, then read while frames are queued */
static int turn(void)
{
	struct fj_nic_regs r;
	struct fj_nic_frame f;
	struct sk_buff *skb;
	int room, n, ret;

	ret = fj_c6_regs(&r);
	if (ret)
		return ret;
	room = fj_nic_send_room(&r);
	while (room > 0 && (cmd_pending() || !skb_queue_empty(&nic.txq))) {
		if (cmd_pending()) {
			n = fj_nic_frame_build(nic.buf, FJ_NIC_FRAME_MAX + 4, FJ_NIC_CMD, 0, nic.cmd, nic.cmd_len);
			cmd_publish(0);
		} else {
			skb = skb_dequeue(&nic.txq);
			n = fj_nic_frame_build(nic.buf, FJ_NIC_FRAME_MAX + 4, FJ_NIC_DATA, 0, skb->data, skb->len);
			if (n) {
				nic.ndev->stats.tx_packets++;
				nic.ndev->stats.tx_bytes += skb->len;
			} else {
				nic.ndev->stats.tx_dropped++;
			}
			dev_kfree_skb(skb);
			if (netif_queue_stopped(nic.ndev) && skb_queue_len(&nic.txq) < C6NIC_TXQ_MAX / 2)
				netif_wake_queue(nic.ndev);
			if (!n)
				continue;
		}
		ret = fj_c6_xfer(FJ_HD_WRDMA, 0, nic.buf, NULL, n);
		if (!ret)
			ret = fj_c6_xfer(FJ_HD_WR_END, 0, NULL, NULL, 0);
		if (ret)
			return ret;
		room--;
	}
	while (fj_nic_can_read(&r)) {
		n = (int)fj_nic_wire_len(r.tx_len);
		if (n < (int)FJ_NIC_HDR || n > FJ_NIC_FRAME_MAX + 4)
			return -EPROTO;
		ret = fj_c6_xfer(FJ_HD_RDDMA, 0, NULL, nic.buf, n);
		if (!ret)
			ret = fj_c6_xfer(FJ_HD_INT0, 0, NULL, NULL, 0);
		if (ret)
			return ret;
		if (!fj_nic_frame_parse(nic.buf, n, &f))
			deliver(&f);
		else
			nic.errors++;
		ret = fj_c6_regs(&r);
		if (ret)
			return ret;
	}
	return 0;
}

static bool work_waits(void)
{
	return cmd_pending() || !skb_queue_empty(&nic.txq);
}

static int link_thread(void *unused)
{
	while (!kthread_should_stop()) {
		bool more;
		int ret;

		mutex_lock(&nic.link_lock);
		ret = turn();
		more = work_waits() || fj_c6_ready();
		mutex_unlock(&nic.link_lock);
		if (ret) {
			nic.errors++;
			nic.last_ret = ret;
			usleep_range(10000, 20000);	/* a torn read or a C6 rebooting: again, not at full speed */
			continue;
		}
		if (!more)
			wait_event_interruptible_timeout(nic.wake, kthread_should_stop() || work_waits(),
							 msecs_to_jiffies(1));
	}
	return 0;
}

/* the first user opens the link, seeds the carrier from the C6's link byte and starts the thread */
static int link_get(void)
{
	struct fj_nic_regs r;
	int ret = 0;

	mutex_lock(&nic.users_lock);
	if (nic.users++)
		goto out;
	nic.buf = kmalloc(FJ_NIC_FRAME_MAX + 4, GFP_KERNEL);
	if (!nic.buf) {
		ret = -ENOMEM;
		goto fail;
	}
	mutex_lock(&nic.link_lock);
	ret = fj_c6_open();
	if (!ret) {
		ret = fj_c6_regs(&r);
		if (ret)
			fj_c6_close();
	}
	mutex_unlock(&nic.link_lock);
	if (ret)
		goto free_buf;
	if (r.link == FJ_NIC_LINK_UP)
		netif_carrier_on(nic.ndev);
	else
		netif_carrier_off(nic.ndev);
	nic.in_head = nic.in_count = 0;
	cmd_publish(0);
	WRITE_ONCE(nic.running, true);
	nic.thread = kthread_run(link_thread, NULL, "c6nic");
	if (IS_ERR(nic.thread)) {
		ret = PTR_ERR(nic.thread);
		WRITE_ONCE(nic.running, false);
		mutex_lock(&nic.link_lock);
		fj_c6_close();
		mutex_unlock(&nic.link_lock);
		goto free_buf;
	}
	goto out;
free_buf:
	kfree(nic.buf);
	nic.buf = NULL;
fail:
	nic.users--;
out:
	mutex_unlock(&nic.users_lock);
	return ret;
}

/* the last user stops the thread and gives the pins back */
static void link_put(void)
{
	mutex_lock(&nic.users_lock);
	if (--nic.users)
		goto out;
	WRITE_ONCE(nic.running, false);
	wake_up_interruptible(&nic.readers);
	kthread_stop(nic.thread);
	nic.thread = NULL;
	mutex_lock(&nic.link_lock);
	fj_c6_close();
	mutex_unlock(&nic.link_lock);
	netif_carrier_off(nic.ndev);
	skb_queue_purge(&nic.txq);
	kfree(nic.buf);
	nic.buf = NULL;
out:
	mutex_unlock(&nic.users_lock);
}

static int c6nic_open(struct net_device *ndev)
{
	int ret = link_get();

	if (!ret)
		netif_start_queue(ndev);
	return ret;
}

static int c6nic_stop(struct net_device *ndev)
{
	netif_stop_queue(ndev);
	link_put();
	return 0;
}

static netdev_tx_t c6nic_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	if (skb->len > ETH_FRAME_LEN) {
		ndev->stats.tx_dropped++;
		dev_kfree_skb(skb);
		return NETDEV_TX_OK;
	}
	skb_queue_tail(&nic.txq, skb);
	if (skb_queue_len(&nic.txq) >= C6NIC_TXQ_MAX)
		netif_stop_queue(ndev);
	wake_up(&nic.wake);
	return NETDEV_TX_OK;
}

static const struct net_device_ops c6nic_ops = {
	.ndo_open = c6nic_open,
	.ndo_stop = c6nic_stop,
	.ndo_start_xmit = c6nic_xmit,
	.ndo_validate_addr = eth_validate_addr,
};

static int c6ctl_open(struct inode *inode, struct file *file)
{
	return link_get();
}

static int c6ctl_release(struct inode *inode, struct file *file)
{
	link_put();
	return 0;
}

/* one command, a frame's payload (op, tag, fields); -EBUSY while the last has not gone yet */
static ssize_t c6ctl_write(struct file *file, const char __user *ubuf, size_t len, loff_t *pos)
{
	ssize_t ret = len;

	if (len < 2 || len > C6NIC_CMD_BYTES)
		return -EINVAL;
	mutex_lock(&nic.cmd_lock);
	if (cmd_pending())
		ret = -EBUSY;
	else if (copy_from_user(nic.cmd, ubuf, len))
		ret = -EFAULT;
	else
		cmd_publish(len);
	mutex_unlock(&nic.cmd_lock);
	if (ret > 0)
		wake_up(&nic.wake);
	return ret;
}

/* one reply or event: its type byte, then its payload */
static ssize_t c6ctl_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct c6nic_ctl c;
	unsigned long flags;
	int ret;

	for (;;) {
		spin_lock_irqsave(&nic.ctl_lock, flags);
		if (nic.in_count) {
			c = nic.in[nic.in_head];
			nic.in_head = (nic.in_head + 1) % C6NIC_CTL_ITEMS;
			nic.in_count--;
			spin_unlock_irqrestore(&nic.ctl_lock, flags);
			break;
		}
		spin_unlock_irqrestore(&nic.ctl_lock, flags);
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(nic.readers, READ_ONCE(nic.in_count) || !READ_ONCE(nic.running));
		if (ret)
			return ret;
		if (!READ_ONCE(nic.running))
			return 0;
	}
	if (len < c.len)
		return -EMSGSIZE;
	return copy_to_user(ubuf, c.b, c.len) ? -EFAULT : c.len;
}

static __poll_t c6ctl_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &nic.readers, wait);
	poll_wait(file, &nic.wake, wait);
	return (READ_ONCE(nic.in_count) ? EPOLLIN | EPOLLRDNORM : 0) |
	       (cmd_pending() ? 0 : EPOLLOUT | EPOLLWRNORM);
}

static const struct file_operations c6ctl_fops = {
	.owner = THIS_MODULE,
	.open = c6ctl_open,
	.release = c6ctl_release,
	.read = c6ctl_read,
	.write = c6ctl_write,
	.poll = c6ctl_poll,
	.llseek = noop_llseek,
};

static struct miscdevice c6ctl_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "c6ctl",
	.fops = &c6ctl_fops,
	.mode = 0600,
};

/* c6-nic looked for; wlan0 and /dev/c6ctl registered when it answers */
static void c6nic_find(struct work_struct *work)
{
	struct fj_nic_regs r;
	int ret;

	mutex_lock(&nic.link_lock);
	ret = fj_c6_open();
	if (!ret) {
		ret = fj_c6_regs(&r);
		fj_c6_close();
	}
	mutex_unlock(&nic.link_lock);
	if (ret && ++nic.find_tries < C6NIC_FIND_TRIES) {
		schedule_delayed_work(&nic.find, msecs_to_jiffies(C6NIC_FIND_MS));
		return;
	}
	if (ret) {
		pr_info("no c6-nic firmware answered on the C6 (%d); wlan0 not registered\n", ret);
		return;
	}
	if (r.version < 1) {
		pr_info("c6-nic %s speaks version %u, not 1; wlan0 not registered\n", r.build, r.version);
		return;
	}
	nic.ndev = alloc_etherdev(0);
	if (!nic.ndev)
		return;
	strscpy(nic.ndev->name, "wlan0", IFNAMSIZ);
	nic.ndev->netdev_ops = &c6nic_ops;
	nic.ndev->max_mtu = ETH_DATA_LEN;
	eth_hw_addr_set(nic.ndev, r.mac);
	netif_carrier_off(nic.ndev);
	ret = register_netdev(nic.ndev);
	if (ret) {
		free_netdev(nic.ndev);
		nic.ndev = NULL;
		pr_err("wlan0 not registered: %d\n", ret);
		return;
	}
	ret = misc_register(&c6ctl_misc);
	if (ret)
		pr_err("/dev/c6ctl not registered: %d\n", ret);
	pr_info("c6-nic %s (version %u) on the C6, as wlan0%s\n", r.build, r.version, ret ? "" : " and /dev/c6ctl");
}

/* on the Fruit Jam only: the link's blocks taken, then the look for c6-nic from work, off the boot's path */
static int __init c6nic_init(void)
{
	int ret;

	if (!of_machine_is_compatible("adafruit,fruit-jam"))
		return 0;
	ret = fj_c6_acquire();
	if (ret) {
		pr_err("PIO2's state machine 2 or DMA 14/15 in use (%d): no wlan0\n", ret);
		return 0;
	}
	skb_queue_head_init(&nic.txq);
	init_waitqueue_head(&nic.wake);
	init_waitqueue_head(&nic.readers);
	spin_lock_init(&nic.ctl_lock);
	mutex_init(&nic.cmd_lock);
	mutex_init(&nic.link_lock);
	mutex_init(&nic.users_lock);
	INIT_DELAYED_WORK(&nic.find, c6nic_find);
	schedule_delayed_work(&nic.find, 0);
	return 0;
}
device_initcall(c6nic_init);
