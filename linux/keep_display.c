// SPDX-License-Identifier: GPL-2.0-only
/*
 * For Debian on the Astro, right before kexec: mediatek-drm leaves the panel and the display path on when the system goes
 * down, so that the EL2 stub (boot/screen.h) can send pictures. Changes nothing but that; gone after the next start.
 */
#include <linux/module.h>
#include <linux/platform_device.h>

static struct platform_driver *display;
static void (*shutdown)(struct platform_device *pdev);

static int __init keep_display_init(void)
{
	struct device_driver *driver = driver_find("mediatek-drm", &platform_bus_type);

	if (!driver)
		return -ENODEV;
	display = to_platform_driver(driver);
	shutdown = display->shutdown;
	display->shutdown = NULL;
	pr_info("keep_display: the panel stays on at shutdown\n");
	return 0;
}

static void __exit keep_display_exit(void)
{
	display->shutdown = shutdown;
}

module_init(keep_display_init);
module_exit(keep_display_exit);
MODULE_DESCRIPTION("Leave the display on for the next kernel");
MODULE_LICENSE("GPL");
