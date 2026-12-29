// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * USB binding and register access.
 */
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/usb.h>

#include "gj_reg.h"
#include "gjallar.h"

#define GJ_USB_REQ		0x05
#define GJ_USB_READ_TIMEOUT_MS	1000
#define GJ_USB_WRITE_TIMEOUT_MS	500
#define GJ_USB_BULK_TIMEOUT_MS	1000

static bool usb3 = true;
module_param(usb3, bool, 0444);
MODULE_PARM_DESC(usb3, "Use USB 3 if possible (default). USB 3 can disturb reception on 2.4 GHz.");

static int usb_reg_xfer(struct gj_dev *gj, u8 dir, u16 addr, u16 len)
{
	bool in = dir == USB_DIR_IN;
	int ret;

	ret = usb_control_msg(gj->udev,
			      in ? usb_rcvctrlpipe(gj->udev, 0) :
				   usb_sndctrlpipe(gj->udev, 0),
			      GJ_USB_REQ,
			      dir | USB_TYPE_VENDOR | USB_RECIP_DEVICE,
			      addr, 0, gj->io_buf, len,
			      in ? GJ_USB_READ_TIMEOUT_MS :
				   GJ_USB_WRITE_TIMEOUT_MS);
	if (ret < 0)
		return ret;

	return ret == len ? 0 : -EIO;
}

/*
 * Registers at 0x00-0xff and 0x1000-0x10ff stay powered when the rest of the
 * chip is off. The chip needs a one byte write to REG_USB_SYNC after each
 * access to them. Like rtw88, repeat the first byte of that access.
 */
static bool needs_sync(u16 addr)
{
	return addr <= 0xff || (addr >= 0x1000 && addr <= 0x10ff);
}

static int reg_access(struct gj_dev *gj, u8 dir, u16 addr, u32 *val, u16 len)
{
	int ret;

	mutex_lock(&gj->io_lock);

	*gj->io_buf = dir == USB_DIR_IN ? 0 : cpu_to_le32(*val);
	ret = usb_reg_xfer(gj, dir, addr, len);
	if (ret)
		goto out;

	if (dir == USB_DIR_IN)
		*val = le32_to_cpu(*gj->io_buf);
	if (needs_sync(addr))
		ret = usb_reg_xfer(gj, USB_DIR_OUT, REG_USB_SYNC, 1);
out:
	mutex_unlock(&gj->io_lock);
	if (ret)
		dev_dbg(gj->dev, "register 0x%04x: %s failed: %d\n", addr,
			dir == USB_DIR_IN ? "read" : "write", ret);
	return ret;
}

int gj_read8(struct gj_dev *gj, u16 addr, u8 *val)
{
	u32 tmp;
	int ret;

	ret = reg_access(gj, USB_DIR_IN, addr, &tmp, 1);
	if (!ret)
		*val = tmp;
	return ret;
}

int gj_read16(struct gj_dev *gj, u16 addr, u16 *val)
{
	u32 tmp;
	int ret;

	ret = reg_access(gj, USB_DIR_IN, addr, &tmp, 2);
	if (!ret)
		*val = tmp;
	return ret;
}

int gj_read32(struct gj_dev *gj, u16 addr, u32 *val)
{
	return reg_access(gj, USB_DIR_IN, addr, val, 4);
}

int gj_write8(struct gj_dev *gj, u16 addr, u8 val)
{
	u32 tmp = val;

	return reg_access(gj, USB_DIR_OUT, addr, &tmp, 1);
}

int gj_write16(struct gj_dev *gj, u16 addr, u16 val)
{
	u32 tmp = val;

	return reg_access(gj, USB_DIR_OUT, addr, &tmp, 2);
}

int gj_write32(struct gj_dev *gj, u16 addr, u32 val)
{
	return reg_access(gj, USB_DIR_OUT, addr, &val, 4);
}

int gj_update8(struct gj_dev *gj, u16 addr, u8 mask, u8 val)
{
	u8 old;
	int ret;

	ret = gj_read8(gj, addr, &old);
	if (ret)
		return ret;
	return gj_write8(gj, addr, (old & ~mask) | (val & mask));
}

int gj_update32(struct gj_dev *gj, u16 addr, u32 mask, u32 val)
{
	u32 old;
	int ret;

	ret = gj_read32(gj, addr, &old);
	if (ret)
		return ret;
	return gj_write32(gj, addr, (old & ~mask) | (val & mask));
}

int gj_run_steps(struct gj_dev *gj, const struct gj_reg_step *steps,
		 size_t count)
{
	size_t i;
	int ret;

	for (i = 0; i < count; i++) {
		const struct gj_reg_step *s = &steps[i];
		u32 all = GENMASK(s->size * 8 - 1, 0), val = 0;

		if (s->mask != all) {
			ret = reg_access(gj, USB_DIR_IN, s->addr, &val,
					 s->size);
			if (ret)
				return ret;
		}
		val = (val & ~s->mask) | (s->val & s->mask);
		ret = reg_access(gj, USB_DIR_OUT, s->addr, &val, s->size);
		if (ret)
			return ret;
	}

	return 0;
}

static int reg_poll(struct gj_dev *gj, u16 addr, u16 len, u32 mask, u32 want,
		    unsigned int timeout_ms)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);
	bool last;
	u32 val;
	int ret;

	do {
		/* Checked before the read, so a slow read gets one more try. */
		last = time_after(jiffies, deadline);
		ret = reg_access(gj, USB_DIR_IN, addr, &val, len);
		if (ret)
			return ret;
		if ((val & mask) == want)
			return 0;
		usleep_range(10, 50);
	} while (!last);

	dev_err(gj->dev, "register 0x%04x is 0x%x, waited for 0x%x in 0x%x\n",
		addr, val, want, mask);
	return -ETIMEDOUT;
}

int gj_poll8(struct gj_dev *gj, u16 addr, u8 mask, u8 want,
	     unsigned int timeout_ms)
{
	return reg_poll(gj, addr, 1, mask, want, timeout_ms);
}

int gj_poll32(struct gj_dev *gj, u16 addr, u32 mask, u32 want,
	      unsigned int timeout_ms)
{
	return reg_poll(gj, addr, 4, mask, want, timeout_ms);
}

/*
 * The other errors come from ending a transfer, or from an adapter that is
 * gone. After these, nothing gets through until the endpoint has been reset.
 */
bool gj_usb_stops_endpoint(int status)
{
	switch (status) {
	case 0:
	case -ENOENT:
	case -ECONNRESET:
	case -ESHUTDOWN:
	case -ENODEV:
	case -ETIMEDOUT:
		return false;
	default:
		return true;
	}
}

int gj_bulk_send(struct gj_dev *gj, void *buf, u32 len)
{
	int ret, sent, tries = 2;

	/* It is stored in a fixed place, so it does not matter if it comes twice. */
	do {
		ret = usb_bulk_msg(gj->udev, gj->pipe_out[0], buf, len, &sent,
				   GJ_USB_BULK_TIMEOUT_MS);
		if (!gj_usb_stops_endpoint(ret))
			break;
		gj->stats.usb_resets++;
		usb_clear_halt(gj->udev, gj->pipe_out[0]);
	} while (--tries);
	if (ret)
		return ret;

	return sent == len ? 0 : -EIO;
}

/* The endpoints out are listed by priority, with the highest first. */
static int find_endpoints(struct gj_dev *gj, struct usb_host_interface *alt)
{
	bool have_in = false;
	unsigned int i;

	for (i = 0; i < alt->desc.bNumEndpoints; i++) {
		struct usb_endpoint_descriptor *ep = &alt->endpoint[i].desc;
		int num = usb_endpoint_num(ep);

		if (usb_endpoint_is_bulk_in(ep) && !have_in) {
			gj->pipe_in = usb_rcvbulkpipe(gj->udev, num);
			have_in = true;
		} else if (usb_endpoint_is_bulk_out(ep) &&
			   gj->bulk_out_count < GJ_MAX_BULK_OUT) {
			gj->pipe_out[gj->bulk_out_count++] =
				usb_sndbulkpipe(gj->udev, num);
		}
	}

	return have_in && gj->bulk_out_count >= 2 ? 0 : -ENODEV;
}

static int gj_usb_probe(struct usb_interface *intf,
			const struct usb_device_id *id)
{
	struct gj_dev *gj;
	int ret;

	gj = gj_wifi_alloc(&intf->dev);
	if (!gj)
		return -ENOMEM;
	gj->udev = interface_to_usbdev(intf);
	mutex_init(&gj->io_lock);
	usb_set_intfdata(intf, gj);

	gj->io_buf = kzalloc(sizeof(*gj->io_buf), GFP_KERNEL);
	if (!gj->io_buf) {
		ret = -ENOMEM;
		goto err_free;
	}
	ret = find_endpoints(gj, intf->cur_altsetting);
	if (ret) {
		dev_err_probe(gj->dev, ret, "bulk endpoints are missing\n");
		goto err_free;
	}
	ret = gj_chip_identify(gj);
	if (ret)
		goto err_free;

	if (usb3) {
		ret = gj_chip_switch_usb(gj);
		if (ret < 0)
			goto err_free;
		if (ret) {
			/* This device is about to disappear. */
			dev_info(gj->dev, "changing to USB 3\n");
			return 0;
		}
	}

	ret = gj_wifi_register(gj);
	if (ret) {
		dev_err_probe(gj->dev, ret, "registering with Wi-Fi failed\n");
		goto err_free;
	}
	return 0;

err_free:
	release_firmware(gj->fw);
	kfree(gj->io_buf);
	gj_wifi_free(gj);
	return ret;
}

static void gj_usb_disconnect(struct usb_interface *intf)
{
	struct gj_dev *gj = usb_get_intfdata(intf);

	gj_wifi_unregister(gj);
	release_firmware(gj->fw);
	kfree(gj->io_buf);
	gj_wifi_free(gj);
}

static const struct usb_device_id gj_usb_ids[] = {
	/* TP-Link Archer T3U Plus */
	{ USB_DEVICE_AND_INTERFACE_INFO(0x2357, 0x0138, 0xff, 0xff, 0xff) },
	{ }
};
MODULE_DEVICE_TABLE(usb, gj_usb_ids);

static struct usb_driver gj_usb_driver = {
	.name = "gjallar",
	.id_table = gj_usb_ids,
	.probe = gj_usb_probe,
	.disconnect = gj_usb_disconnect,
	.disable_hub_initiated_lpm = 1,
};
module_usb_driver(gj_usb_driver);

MODULE_DESCRIPTION("Driver for Realtek RTL8812BU/RTL8822BU USB Wi-Fi adapters");
MODULE_FIRMWARE(GJ_FW_NAME);
MODULE_LICENSE("GPL");
