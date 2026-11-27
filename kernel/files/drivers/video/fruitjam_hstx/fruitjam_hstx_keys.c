// SPDX-License-Identifier: GPL-2.0-only
// Copyright (C) 2026 Brad Hawthorne
/*
 * The display console's keyboard: an input handler on every keyboard (any
 * input device with letter keys) that types into ttyFJ0 through the US
 * keymap (fruitjam_hstx_keymap.c). Presses and the driver's repeats type.
 * A program that grabs a keyboard (EVIOCGRAB) takes its keys away from the
 * console until it lets go.
 */
#define pr_fmt(fmt) "fruitjam-hstx: " fmt

#include <linux/debugfs.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "fruitjam_hstx_drv.h"
#include "fruitjam_hstx_keymap.h"

/*
 * The modifiers are read from the keyboard's own key state, which the input
 * core keeps before the event reaches handlers, so a release the console
 * missed (while a program held a grab) never leaves one stuck. Caps Lock's
 * toggle is the console's, for every keyboard.
 */
static DEFINE_SPINLOCK(keys_lock);
static bool caps;
/* debugfs fjcon_keys/: presses of keys other than modifiers, the bytes they typed, and bytes with no tty yet */
static u32 key_presses, bytes_typed, bytes_dropped;

static bool held(const struct input_dev *dev, unsigned int a, unsigned int b)
{
	return test_bit(a, dev->key) || test_bit(b, dev->key);
}

static void fjkeys_event(struct input_handle *handle, unsigned int type, unsigned int code, int value)
{
	const struct input_dev *dev = handle->dev;
	unsigned int mods, n;
	unsigned long flags;
	u8 out[FJ_KEYMAP_MAX];

	if (type != EV_KEY || (value != 1 && value != 2) || fj_keymap_modifier(code))
		return;
	spin_lock_irqsave(&keys_lock, flags);
	if (value == 1)
		key_presses++;
	if (code == KEY_CAPSLOCK) {
		if (value == 1)
			caps = !caps;
		spin_unlock_irqrestore(&keys_lock, flags);
		return;
	}
	mods = caps ? FJ_KEYMAP_CAPS : 0;
	spin_unlock_irqrestore(&keys_lock, flags);
	if (held(dev, KEY_LEFTSHIFT, KEY_RIGHTSHIFT))
		mods |= FJ_KEYMAP_SHIFT;
	if (held(dev, KEY_LEFTCTRL, KEY_RIGHTCTRL))
		mods |= FJ_KEYMAP_CTRL;
	if (held(dev, KEY_LEFTALT, KEY_RIGHTALT))
		mods |= FJ_KEYMAP_ALT;
	n = fj_keymap_bytes(code, mods, out);
	if (!n)
		return;
	if (!fj_hstx_con_ready()) {
		bytes_dropped += n;
		return;
	}
	bytes_typed += n;
	fj_hstx_con_input(out, n);
}

static int fjkeys_connect(struct input_handler *handler, struct input_dev *dev, const struct input_device_id *id)
{
	struct input_handle *handle;
	int err;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;
	handle->dev = dev;
	handle->handler = handler;
	handle->name = "fjcon";
	err = input_register_handle(handle);
	if (err)
		goto out_free;
	err = input_open_device(handle);
	if (err)
		goto out_unregister;
	pr_info("console keyboard: %s\n", dev->name);
	return 0;

out_unregister:
	input_unregister_handle(handle);
out_free:
	kfree(handle);
	return err;
}

static void fjkeys_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id fjkeys_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT | INPUT_DEVICE_ID_MATCH_KEYBIT,
		.evbit = { BIT_MASK(EV_KEY) },
		.keybit = { [BIT_WORD(KEY_A)] = BIT_MASK(KEY_A) },
	},
	{ }
};

static struct input_handler fjkeys_handler = {
	.event = fjkeys_event,
	.connect = fjkeys_connect,
	.disconnect = fjkeys_disconnect,
	.name = "fjcon",
	.id_table = fjkeys_ids,
};

static int __init fjkeys_init(void)
{
	struct dentry *d = debugfs_create_dir("fjcon_keys", NULL);

	debugfs_create_u32("presses", 0444, d, &key_presses);
	debugfs_create_u32("typed", 0444, d, &bytes_typed);
	debugfs_create_u32("dropped", 0444, d, &bytes_dropped);
	return input_register_handler(&fjkeys_handler);
}
device_initcall(fjkeys_init);
