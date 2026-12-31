// SPDX-License-Identifier: GPL-2.0-only
/*
 * For Debian on the Astro, right before kexec: three drivers leave their DMA running when the system goes down, and what it writes would
 * then land in the next kernel's memory. As the very last thing, after all drivers' own shutdown and with one core left, this
 *   - takes the USB device port off the bus and stops its queues (mtu3). The EL2 stub's own start (boot/usb.h) begins with the same
 *   - halts the USB host controller (xhci-mtk), which runs all the time on this port, also while it is a device
 *   - stops the DMA of the serial port to the Wi-Fi and Bluetooth chip (btif), by which Bluetooth's packets come at any time
 * Only for a kexec. The chip itself, its supplies and the controllers' clocks stay as they are, as macOS's drivers need them.
 *
 * Not needed: the storage has a shutdown of its own (or keep_ufs.c), the display only reads, Wi-Fi's rings are in memory that is reserved
 * for them, and GPU, video and sound have nothing to do once the programs have ended.
 */
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/reboot.h>
#include <linux/syscore_ops.h>

/* The xHCI standard: the operational registers are behind the capabilities, whose length is the first byte */
#define USB_HOST 0x11200000
#define USBCMD 0x00
#define CMD_RUN BIT(0)
#define USBSTS 0x04
#define STS_HALT BIT(0)
/* mtu3_hw_regs.h */
#define USB_MAC 0x11201000
#define TXQCSR(n) (0x510 + 0x10 * ((n) - 1))
#define RXQCSR(n) (0x610 + 0x10 * ((n) - 1))
#define QMU_Q_ACTIVE BIT(15)
#define QMU_Q_STOP BIT(2)
#define POWER_MANAGEMENT 0x2404
#define SOFT_CONN BIT(6)
#define ENDPOINTS 8
/* The channels of the AP's DMA for btif: to the chip, from the chip (btif_dma_priv.h) */
#define APDMA_BTIF 0x10217d80
#define APDMA_RX 0x80
#define DMA_EN 0x08
#define DMA_RST 0x0c
#define DMA_STOP 0x10
#define DMA_ADDR 0x1c

static struct device *usb, *host, *btif;
static struct clk *clocks[2]; /* btif's port and its DMA */
static void __iomem *usb_regs, *host_regs, *dma_regs;
static bool kexec_now;

static int note_kexec(struct notifier_block *nb, unsigned long event, void *command)
{
	kexec_now = event == SYS_RESTART && command && !strcmp(command, "kexec reboot"); /* what kernel_kexec() says */
	return NOTIFY_DONE;
}
static struct notifier_block notifier = { .notifier_call = note_kexec };

static u32 stop_usb(void)
{
	u32 running = 0, value;
	int n;

	writel(readl(usb_regs + POWER_MANAGEMENT) & ~SOFT_CONN, usb_regs + POWER_MANAGEMENT);
	for (n = 1; n <= ENDPOINTS; n++) {
		void __iomem *queues[2] = { usb_regs + RXQCSR(n), usb_regs + TXQCSR(n) };
		int i;

		for (i = 0; i < 2; i++) {
			if (!(readl(queues[i]) & QMU_Q_ACTIVE))
				continue;
			writel(QMU_Q_STOP, queues[i]);
			if (readl_poll_timeout_atomic(queues[i], value, !(value & QMU_Q_ACTIVE), 1, 1000))
				running |= BIT(n + 16 * i);
		}
	}
	return running;
}

static u32 stop_host(void)
{
	void __iomem *regs = host_regs + (readl(host_regs) & 0xff);
	u32 value;

	writel(readl(regs + USBCMD) & ~CMD_RUN, regs + USBCMD);
	return readl_poll_timeout_atomic(regs + USBSTS, value, value & STS_HALT, 10, 20000) ? 1 : 0;
}

static u32 stop_channel(void __iomem *channel)
{
	u32 value;

	if (!(readl(channel + DMA_EN) & 1))
		return 0;
	writel(1, channel + DMA_STOP);
	if (!readl_poll_timeout_atomic(channel + DMA_EN, value, !(value & 1), 1, 1000))
		return 0;
	writel(1, channel + DMA_RST); /* what the driver does before a start */
	return readl_poll_timeout_atomic(channel + DMA_EN, value, !(value & 1), 1, 1000) ? 1 : 0;
}

/* For Debian after its next start (/var/lib/systemd/pstore/pmsg-ramoops-0), as in keep_ufs.c: a mark, the next place, the size, the text */
#define NOTES_AT 0x4d0e0000
#define NOTES_MARK 0x43474244
static u32 *notes;

static void stop_all(void *data)
{
	u32 at, usb_left, host_left, rx_left, tx_left;
	char text[160];
	int size;

	if (!kexec_now)
		return;
	at = readl(dma_regs + APDMA_RX + DMA_ADDR);
	usb_left = stop_usb();
	host_left = stop_host();
	rx_left = stop_channel(dma_regs + APDMA_RX);
	tx_left = stop_channel(dma_regs);
	clk_disable(clocks[1]);
	clk_disable(clocks[0]);
	size = scnprintf(text, sizeof(text), "stop_dma: %s: usb %x, host %u, btif %u %u, its buffer was at %x\n",
			 usb_left | host_left | rx_left | tx_left ? "STILL RUNNING" : "all stopped", usb_left, host_left, rx_left, tx_left, at);
	pr_info("%s", text);
	if (notes && notes[0] == NOTES_MARK && notes[2] + size < 2048) {
		memcpy((char *)(notes + 3) + ALIGN(notes[2], 8), text, size); /* after keep_ufs.c's */
		notes[1] = notes[2] = ALIGN(notes[2], 8) + size;
		wmb();
	}
}
static const struct syscore_ops last = { .shutdown = stop_all };
static struct syscore syscore = { .ops = &last };

static int __init stop_dma_init(void)
{
	static const char *const names[2] = { "btifc", "apdmac" };
	int error = -ENODEV, n = 0;

	usb = bus_find_device_by_name(&platform_bus_type, NULL, "11201000.usb");
	host = bus_find_device_by_name(&platform_bus_type, NULL, "11200000.usb");
	btif = bus_find_device_by_name(&platform_bus_type, NULL, "1100c000.btif");
	if (!usb || !host || !btif)
		goto out;
	usb_regs = ioremap(USB_MAC, 0x2800);
	host_regs = ioremap(USB_HOST, 0x1000);
	dma_regs = ioremap(APDMA_BTIF, 0x100);
	error = -ENOMEM;
	if (!usb_regs || !host_regs || !dma_regs)
		goto out;
	for (; n < 2; n++) {
		clocks[n] = clk_get(btif, names[n]);
		error = PTR_ERR_OR_ZERO(clocks[n]);
		if (error)
			goto out;
		error = clk_prepare_enable(clocks[n]);
		if (error) {
			clk_put(clocks[n]);
			goto out;
		}
	}
	error = pm_runtime_resume_and_get(usb); /* its clocks stay on to the end */
	if (error)
		goto out;
	error = pm_runtime_resume_and_get(host);
	if (!error) {
		error = register_reboot_notifier(&notifier);
		if (error)
			pm_runtime_put(host);
	}
	if (error) {
		pm_runtime_put(usb);
		goto out;
	}
	notes = memremap(NOTES_AT, SZ_4K, MEMREMAP_WC);
	register_syscore(&syscore);
	pr_info("stop_dma: ready; btif's DMA %u %u, its buffer at %x\n", readl(dma_regs + DMA_EN) & 1, readl(dma_regs + APDMA_RX + DMA_EN) & 1,
		readl(dma_regs + APDMA_RX + DMA_ADDR));
	return 0;
out:
	while (n--) {
		clk_disable_unprepare(clocks[n]);
		clk_put(clocks[n]);
	}
	if (usb_regs)
		iounmap(usb_regs);
	if (host_regs)
		iounmap(host_regs);
	if (dma_regs)
		iounmap(dma_regs);
	put_device(usb);
	put_device(host);
	put_device(btif);
	return error;
}

module_init(stop_dma_init); /* no exit: it stays to the end */
MODULE_DESCRIPTION("Stop the DMA that Linux's drivers leave running at a kexec");
MODULE_LICENSE("GPL");
