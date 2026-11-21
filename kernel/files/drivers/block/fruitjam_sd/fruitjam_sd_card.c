// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The Fruit Jam's SD card, brought up shortly after boot, off the init path: the card is identified, checked, its
 * bus trained for high speed, and the block device (/dev/fjsd, /dev/fjsd1) registered, so that a userland with no
 * program to open the card first still finds its partitions to mount.
 */
#define pr_fmt(fmt) "fruitjam-sd: " fmt

#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/string.h>

#include "fruitjam_sd.h"
#include "fruitjam_sd_blk.h"

static DEFINE_MUTEX(fj_sd_lock);
static bool fj_sd_ready;
static u32 fj_sd_part_lba;
static u64 fj_sd_card_sectors;	/* the whole card, for the gendisk */

/* The last sector, read back once: a card left mid-transfer by a failed write answers only after a new init. */
static bool fj_sd_read_last(u64 last, u8 *sec)
{
	struct fruitjam_sd_info info;
	size_t n = fruitjam_sd_read(last, sec);

	if (n == 512)
		return true;
	/*
	 * The engine's own ready flag does not know that the card stopped answering, so one re-initialization and
	 * one more read keep the recovery inside this bring-up.
	 */
	fruitjam_sd_get_info(&info);
	pr_err("last_lba=%llu failed error=%d n=%zu; re-initialising once\n",
	       (unsigned long long)last, (int)info.error, n);
	fruitjam_sd_shutdown();
	if (!fruitjam_sd_init()) {
		fruitjam_sd_get_info(&info);
		pr_err("re-init failed error=%d\n", (int)info.error);
		return false;
	}
	n = fruitjam_sd_read(last, sec);
	if (n == 512)
		return true;
	fruitjam_sd_get_info(&info);
	pr_err("last_lba=%llu failed again after re-init error=%d n=%zu\n",
	       (unsigned long long)last, (int)info.error, n);
	fruitjam_sd_shutdown();
	return false;
}

/*
 * The engine's range guard, held to three reads past the card: each must be refused before it reaches the wire
 * (FJ_SD_RANGE, the buffer untouched). A guard that let one through would let a filesystem's bad block number do
 * the same.
 */
static bool fj_sd_range_held(u64 sectors, u8 *sec)
{
	static const u8 poison = 0xa5;
	const u64 bad[3] = { sectors, 0x100000000ull, ~0ull };
	struct fruitjam_sd_info info;
	unsigned int i, rejects = 0;
	size_t n;

	for (i = 0; i < 3; ++i) {
		memset(sec, poison, 512);
		n = fruitjam_sd_read(bad[i], sec);
		fruitjam_sd_get_info(&info);
		if (n == 0 && info.error == FJ_SD_RANGE && sec[0] == poison && sec[511] == poison)
			++rejects;
		else
			pr_err("range reject fail i=%u n=%zu err=%d g0=%02x\n", i, n, (int)info.error, sec[0]);
	}
	if (rejects != 3)
		return false;
	pr_info("range_ok rejects=%u\n", rejects);
	return true;
}

/* Partition 1 of an MBR in sector 0, for its first sector: the sector below it is the high-speed write trial's. */
static void fj_sd_partition_1(u64 sectors, u8 *sec)
{
	const u8 *e = sec + 446;
	u32 lba, count;

	fj_sd_part_lba = 0;
	if (fruitjam_sd_read(0, sec) != 512 || sec[510] != 0x55 || sec[511] != 0xaa) {
		pr_info("no usable partition table; whole card only\n");
		return;
	}
	lba = e[8] | (u32)e[9] << 8 | (u32)e[10] << 16 | (u32)e[11] << 24;
	count = e[12] | (u32)e[13] << 8 | (u32)e[14] << 16 | (u32)e[15] << 24;
	if (!count || !lba || (u64)lba >= sectors) {
		pr_info("no usable partition table; whole card only\n");
		return;
	}
	fj_sd_part_lba = lba;
	pr_info("partition 1 type %02x, %u sectors at %u\n", e[4], count, lba);
}

/*
 * High speed, trained at every bring-up: CMD6 switches a card that offers it, the receiver is swept rung by rung over
 * eight sectors read first at default speed, and the card stays at the highest rung whose kept point read a stream
 * exact; a card that holds none goes back to the default receiver (fruitjam_sd.c). The writes' speed is tried on the
 * sector below the first partition, which no filesystem owns. About a tenth of a second, the lease held.
 */
static void fj_sd_train(void)
{
	u8 *scratch = kmalloc(FRUITJAM_SD_HS_SECTORS * 512, GFP_KERNEL);
	struct fruitjam_sd_hs hs;

	if (!scratch)
		return;
	fruitjam_sd_hs_train(scratch, true, fj_sd_part_lba > 1 ? fj_sd_part_lba - 1 : 0);
	kfree(scratch);
	fruitjam_sd_hs_get(&hs);
	if (hs.kept)
		pr_info("high speed: %u cycles a bit, %u kHz, trained in %u us; writes %s\n", hs.kept,
			324000u / hs.kept, hs.us, hs.tx_fast ? "at speed" : "at the default timing");
	else
		pr_info("default speed (high speed switched=%d error=%d rungs=%u)\n", hs.switched,
			(int)hs.error, hs.rungs);
}

/*
 * The card is ready because it answered: it identified, reported its capacity, read its last sector and refused
 * three out-of-range reads. What filesystem is on it is not this driver's question.
 */
static int fj_sd_ensure_ready(void)
{
	struct fruitjam_sd_info info;
	u8 *sec;
	int ret = -EIO;

	if (fj_sd_ready)
		return 0;
	sec = kmalloc(512, GFP_KERNEL);
	if (!sec)
		return -ENOMEM;
	fruitjam_sd_lease_acquire();	/* the whole bring-up as one lease: nothing interleaves with it */
	if (!fruitjam_sd_init()) {
		fruitjam_sd_get_info(&info);
		pr_err("init failed error=%d\n", (int)info.error);
		goto out;
	}
	fruitjam_sd_get_info(&info);
	pr_info("init ok sectors=%llu bytes=%llu hc=%d\n", (unsigned long long)info.sectors,
		(unsigned long long)info.capacity_bytes, info.high_capacity ? 1 : 0);
	if (!info.sectors) {
		pr_err("capacity sectors=0\n");
		fruitjam_sd_shutdown();
		goto out;
	}
	if (!fj_sd_read_last(info.sectors - 1, sec))
		goto out;
	pr_info("last_lba=%llu ok\n", (unsigned long long)(info.sectors - 1));
	if (!fj_sd_range_held(info.sectors, sec)) {
		fruitjam_sd_shutdown();
		goto out;
	}
	fj_sd_partition_1(info.sectors, sec);
	fj_sd_train();
	fj_sd_card_sectors = info.sectors;
	fj_sd_ready = true;
	ret = 0;
out:
	fruitjam_sd_lease_release();
	kfree(sec);
	return ret;
}

/* The card is brought up shortly after boot, off the init path, so no program has to open it first. */
static void fj_sd_boot_bring_up(struct work_struct *work)
{
	u64 card_sectors = 0;
	int ret;

	mutex_lock(&fj_sd_lock);
	ret = fj_sd_ensure_ready();
	if (!ret)
		card_sectors = fj_sd_card_sectors;
	mutex_unlock(&fj_sd_lock);
	if (ret) {
		pr_warn("boot bring-up did not identify a card (%d); nothing tries again before the next boot\n", ret);
		return;
	}
	/*
	 * Outside the lock on purpose: add_disk() scans the partition table, which reads sector 0 through
	 * submit_bio on this thread and re-enters the SD engine.
	 */
	ret = fruitjam_sd_blk_register(card_sectors);
	if (ret)
		pr_warn("blk register err=%d\n", ret);
}
static DECLARE_DELAYED_WORK(fj_sd_boot_work, fj_sd_boot_bring_up);

static int __init fj_sd_card_init(void)
{
	schedule_delayed_work(&fj_sd_boot_work, msecs_to_jiffies(500));
	return 0;
}

static void __exit fj_sd_card_exit(void)
{
	cancel_delayed_work_sync(&fj_sd_boot_work);
	fruitjam_sd_blk_unregister();
	mutex_lock(&fj_sd_lock);
	if (fj_sd_ready)
		fruitjam_sd_shutdown();
	fj_sd_ready = false;
	mutex_unlock(&fj_sd_lock);
}

module_init(fj_sd_card_init);
module_exit(fj_sd_card_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Fruit Jam SD card: native four-bit bus on PIO and DMA, as a block device");
MODULE_AUTHOR("Brad Hawthorne <brad@sim.vu>");
