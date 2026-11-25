// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/* The Fruit Jam's SD card as /dev/fjsd: bios go straight to the engine, no request queue or MMC core */
#define pr_fmt(fmt) "fruitjam-sd: " fmt

#include <linux/module.h>
#include <linux/blkdev.h>
#include <linux/fs.h>
#include <linux/sched.h>
#include <linux/slab.h>

#include "fruitjam_sd.h"
#include "fruitjam_sd_blk.h"

#define FJ_SD_BLK_NAME	"fjsd"
#define FJ_SD_SECT_SIZE	512

static struct gendisk *fj_sd_disk;
static bool fj_sd_blk_registered;
static sector_t fj_sd_lba_len;

/* A run of sectors read as one CMD18 stream. */
static int fj_sd_read_run(sector_t start, u8 *const outs[], unsigned int n)
{
	return fruitjam_sd_read_v((u64)start, outs, n) == (size_t)n * FJ_SD_SECT_SIZE ? 0 : -EIO;
}

static void fj_sd_submit_bio(struct bio *bio)
{
	struct bio_vec bvec;
	struct bvec_iter iter;
	sector_t sector = bio->bi_iter.bi_sector;
	int writing = op_is_write(bio_op(bio));
	u8 *outs[FRUITJAM_SD_STREAM_MAX];
	sector_t run_start = sector;
	unsigned int run = 0;
	int err = 0;

	if (sector + (bio_sectors(bio)) > fj_sd_lba_len) {
		err = -EIO;
		goto done;
	}

	bio_for_each_segment(bvec, bio, iter) {
		void *buf;
		u32 nsect, i;
		u8 *p;

		if (bvec.bv_len & (FJ_SD_SECT_SIZE - 1)) {
			err = -EINVAL;
			break;
		}
		nsect = bvec.bv_len / FJ_SD_SECT_SIZE;
		if (!writing) {
			/* Gather a read's sectors across pages into CMD18 streams; no highmem here */
			p = bvec_virt(&bvec);
			for (i = 0; i < nsect && !err; ++i) {
				outs[run++] = p + i * FJ_SD_SECT_SIZE;
				if (run == FRUITJAM_SD_STREAM_MAX) {
					err = fj_sd_read_run(run_start, outs, run);
					run_start += run;
					run = 0;
					cond_resched();		/* between streams, as between sectors below */
				}
			}
			if (err)
				break;
			sector += nsect;
			continue;
		}
		buf = kmap_local_page(bvec.bv_page) + bvec.bv_offset;
		p = buf;
		if (nsect > 1) {
			/* CMD25 for a segment's contiguous sectors, 16 at most a command */
			u32 left = nsect;
			u64 abs = (u64)sector;

			while (left) {
				u32 chunk = left > 16u ? 16u : left;
				size_t n = fruitjam_sd_write_n(abs, p, chunk);

				if (n != (size_t)chunk * FJ_SD_SECT_SIZE) {
					err = -EIO;
					break;
				}
				p += chunk * FJ_SD_SECT_SIZE;
				abs += chunk;
				left -= chunk;
				/* Preemption point: an interrupt returning to kernel code does not reschedule on this core */
				cond_resched();
			}
		} else {
			for (i = 0; i < nsect; ++i) {
				u64 abs = (u64)sector + i;
				size_t n = fruitjam_sd_write(abs, p);

				if (n != FJ_SD_SECT_SIZE) {
					err = -EIO;
					break;
				}
				p += FJ_SD_SECT_SIZE;
				cond_resched();		/* between sectors, as above */
			}
		}
		kunmap_local(buf);
		if (err)
			break;
		sector += nsect;
	}
	if (!err && run)
		err = fj_sd_read_run(run_start, outs, run);

done:
	bio->bi_status = errno_to_blk_status(err);
	bio_endio(bio);
}

static const struct block_device_operations fj_sd_fops = {
	.owner		= THIS_MODULE,
	.submit_bio	= fj_sd_submit_bio,
};

int fruitjam_sd_blk_register(u64 card_sectors)
{
	struct queue_limits lim = {
		.logical_block_size	= FJ_SD_SECT_SIZE,
		.physical_block_size	= FJ_SD_SECT_SIZE,
		/* max_hw_sectors left 0: blk_validate_limits() sets its default, at least PAGE_SECTORS */
	};
	int ret;

	if (fj_sd_blk_registered)
		return 0;
	if (!card_sectors) {
		pr_warn("card_sectors=0, skip gendisk\n");
		return -EINVAL;
	}

	fj_sd_lba_len = card_sectors;

	fj_sd_disk = blk_alloc_disk(&lim, NUMA_NO_NODE);
	if (IS_ERR(fj_sd_disk)) {
		ret = PTR_ERR(fj_sd_disk);
		fj_sd_disk = NULL;
		pr_err("blk_alloc_disk failed err=%d\n", ret);
		return ret;
	}

	strscpy(fj_sd_disk->disk_name, FJ_SD_BLK_NAME, DISK_NAME_LEN);
	fj_sd_disk->fops = &fj_sd_fops;
	/* major 0: a dynamic major and extended dev_t, which add_disk() takes only with minors 0 */
	fj_sd_disk->major = 0;
	fj_sd_disk->first_minor = 0;
	fj_sd_disk->minors = 0;
	/* add_disk() reads sector 0 on this thread: the caller has released the bring-up's lock */
	set_capacity(fj_sd_disk, fj_sd_lba_len);
	set_disk_ro(fj_sd_disk, 0);

	ret = add_disk(fj_sd_disk);
	if (ret) {
		pr_err("add_disk failed err=%d\n", ret);
		put_disk(fj_sd_disk);
		fj_sd_disk = NULL;
		return ret;
	}
	fj_sd_blk_registered = true;
	pr_info("/dev/%s whole disk sectors=%llu (RW, partitions scanned)\n",
		fj_sd_disk->disk_name, (unsigned long long)fj_sd_lba_len);
	return 0;
}

void fruitjam_sd_blk_unregister(void)
{
	if (fj_sd_disk) {
		del_gendisk(fj_sd_disk);
		put_disk(fj_sd_disk);
		fj_sd_disk = NULL;
	}
	fj_sd_blk_registered = false;
}
