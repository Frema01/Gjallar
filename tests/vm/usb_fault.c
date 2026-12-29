// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Make a USB endpoint stop, for the VM tests. Never load this on a real
 * machine.
 *
 * An error on the USB cable stops an endpoint in the host controller. From
 * then on every transfer fails with -EPROTO, until the driver has ended all
 * transfers on that endpoint and reset it. The simulated host controller has
 * no such errors, so this module adds them for the test adapter.
 *
 * echo "<endpoint address> <resets>" > /sys/kernel/debug/usb_fault
 *
 * stops an endpoint, and it takes that many resets before it works again.
 * Reading the file tells how many resets were done, how many came while there
 * were still transfers, and how many transfers failed.
 */
#include <linux/debugfs.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>

#define TEST_VENDOR	0x2357

#if defined(CONFIG_ARM64)
#define ARG(regs, n)	((regs)->regs[n])
#elif defined(CONFIG_X86_64)
#define ARG(regs, n)	(*((n) == 0 ? &(regs)->di : (n) == 1 ? &(regs)->si : \
			   &(regs)->dx))
#else
#error "not supported"
#endif

static DEFINE_SPINLOCK(fault_lock);
static unsigned int fault_ep, resets_left, resets, too_early, failed;

static bool is_stopped(const struct usb_device *udev, unsigned int address)
{
	return resets_left && address == fault_ep &&
	       le16_to_cpu(udev->descriptor.idVendor) == TEST_VENDOR;
}

static unsigned int address_of(const struct urb *urb)
{
	return usb_pipeendpoint(urb->pipe) |
	       (usb_pipein(urb->pipe) ? USB_DIR_IN : 0);
}

/* int usb_submit_urb(struct urb *urb, gfp_t mem_flags) */
static int before_submit(struct kprobe *p, struct pt_regs *regs)
{
	struct urb *urb = (struct urb *)ARG(regs, 0);

	/* What is sent now must not reach the adapter. */
	if (urb && urb->dev && usb_pipeout(urb->pipe) &&
	    is_stopped(urb->dev, address_of(urb)))
		urb->transfer_buffer_length = 0;
	return 0;
}

/* void usb_hcd_giveback_urb(struct usb_hcd *hcd, struct urb *urb, int status) */
static int before_giveback(struct kprobe *p, struct pt_regs *regs)
{
	struct urb *urb = (struct urb *)ARG(regs, 1);

	if (!is_stopped(urb->dev, address_of(urb)) || urb->unlinked)
		return 0;
	ARG(regs, 2) = (unsigned long)-EPROTO;
	urb->actual_length = 0;
	failed++;
	return 0;
}

/* void usb_hcd_reset_endpoint(struct usb_device *, struct usb_host_endpoint *) */
static int before_reset(struct kprobe *p, struct pt_regs *regs)
{
	struct usb_device *udev = (struct usb_device *)ARG(regs, 0);
	struct usb_host_endpoint *ep = (struct usb_host_endpoint *)ARG(regs, 1);
	unsigned long flags;

	spin_lock_irqsave(&fault_lock, flags);
	if (is_stopped(udev, ep->desc.bEndpointAddress)) {
		if (list_empty(&ep->urb_list)) {
			resets++;
			resets_left--;
		} else {
			too_early++;	/* xHCI refuses this too */
		}
	}
	spin_unlock_irqrestore(&fault_lock, flags);
	return 0;
}

static struct kprobe probes[] = {
	{ .symbol_name = "usb_submit_urb", .pre_handler = before_submit },
	{ .symbol_name = "usb_hcd_giveback_urb",
	  .pre_handler = before_giveback },
	{ .symbol_name = "usb_hcd_reset_endpoint",
	  .pre_handler = before_reset },
};

static ssize_t fault_write(struct file *file, const char __user *from,
			   size_t len, loff_t *pos)
{
	unsigned int ep, count;
	char buf[32];

	if (len >= sizeof(buf) || copy_from_user(buf, from, len))
		return -EINVAL;
	buf[len] = 0;
	if (sscanf(buf, "%i %u", &ep, &count) != 2)
		return -EINVAL;
	spin_lock_irq(&fault_lock);
	fault_ep = ep;
	resets = 0;
	too_early = 0;
	failed = 0;
	resets_left = count;
	spin_unlock_irq(&fault_lock);
	return len;
}

static ssize_t fault_read(struct file *file, char __user *to, size_t len,
			  loff_t *pos)
{
	char buf[96];
	int n = scnprintf(buf, sizeof(buf),
			  "resets=%u too_early=%u failed=%u left=%u\n",
			  resets, too_early, failed, resets_left);

	return simple_read_from_buffer(to, len, pos, buf, n);
}

static const struct file_operations fault_fops = {
	.owner = THIS_MODULE,
	.read = fault_read,
	.write = fault_write,
};

static struct dentry *fault_file;

static int __init fault_init(void)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(probes); i++) {
		ret = register_kprobe(&probes[i]);
		if (ret) {
			while (i--)
				unregister_kprobe(&probes[i]);
			return ret;
		}
	}
	fault_file = debugfs_create_file("usb_fault", 0600, NULL, NULL,
					 &fault_fops);
	return 0;
}

static void __exit fault_exit(void)
{
	unsigned int i;

	debugfs_remove(fault_file);
	for (i = 0; i < ARRAY_SIZE(probes); i++)
		unregister_kprobe(&probes[i]);
}

module_init(fault_init);
module_exit(fault_exit);
MODULE_DESCRIPTION("Stops USB endpoints of the simulated adapter");
MODULE_LICENSE("GPL");
