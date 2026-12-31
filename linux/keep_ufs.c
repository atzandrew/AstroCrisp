// SPDX-License-Identifier: GPL-2.0-only
/*
 * For Debian on the Astro, right before a kexec into macOS that is to read the built-in storage (kext/astro_ufs.cpp): the
 * storage, its link and the controller's clocks stay on, instead of being switched off when the system goes down.
 *
 * Only for a kexec, and only if all of this holds at the very end, when every program is gone:
 *   - each file system on the storage is read-only or not mounted, and nothing else holds a part of it
 *   - each disk takes no more requests, and has none left
 *   - SYNCHRONIZE CACHE, sent after that, ended without any error on each disk
 *   - the storage does no background operations, and nothing is left in the controller
 * If not, or for a normal restart, the driver's own shutdown runs as always. Sends nothing else, and is gone after the next start.
 */
#include <linux/blkdev.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/reboot.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_driver.h>
#include <scsi/scsi_host.h>
#include <scsi/scsi_proto.h>
#include <ufs/ufshcd.h>

static struct device_driver *wlun;
static void (*normal_shutdown)(struct device *dev);
static bool kexec_now;

static int note_kexec(struct notifier_block *nb, unsigned long event, void *command)
{
	kexec_now = event == SYS_RESTART && command && !strcmp(command, "kexec reboot"); /* what kernel_kexec() says */
	return NOTIFY_DONE;
}
static struct notifier_block notifier = { .notifier_call = note_kexec };

/* Whether something could still write to this partition */
static bool part_in_use(struct block_device *part)
{
	bool used = false;

	mutex_lock(&part->bd_holder_lock);
	if (part->bd_holder)
		used = part->bd_holder_ops != &fs_holder_ops || !sb_rdonly((struct super_block *)part->bd_holder);
	mutex_unlock(&part->bd_holder_lock);
	if (used)
		pr_warn("keep_ufs: %pg is in use\n", part);
	return used;
}

static bool disk_in_use(struct gendisk *disk)
{
	struct block_device *part;
	int claims = 0;
	unsigned long i;

	/* No partition comes or goes any more: all programs have ended */
	xa_for_each_start(&disk->part_tbl, i, part, 1) {
		if (part_in_use(part))
			return true;
		claims += part->bd_holders;
	}
	/* The disk as a whole counts each claim of a partition, and twice each of its own. Its bd_holder is only a mark then (bd_finish_claiming()) */
	if (disk->part0->bd_holders == claims)
		return false;
	pr_warn("keep_ufs: %s is in use: %d claims, %d of them for partitions\n", disk->disk_name, disk->part0->bd_holders, claims);
	return true;
}

static int synchronize_cache(struct scsi_device *sdev)
{
	const unsigned char command[16] = { sdev->use_16_for_sync ? SYNCHRONIZE_CACHE_16 : SYNCHRONIZE_CACHE };
	const struct scsi_exec_args args = { .req_flags = BLK_MQ_REQ_PM };

	return scsi_execute_cmd(sdev, command, REQ_OP_DRV_IN, NULL, 0, 60 * HZ, 0, &args);
}

static const char *finish_disks(struct ufs_hba *hba)
{
	const char *why = NULL;
	struct scsi_device *sdev;
	unsigned int disks = 0;

	shost_for_each_device(sdev, hba->host) {
		if (sdev == hba->ufs_device_wlun)
			continue;
		if (sdev->type == TYPE_DISK && (!sdev->request_queue->disk || disk_in_use(sdev->request_queue->disk)))
			why = "a disk is in use";
		else if (pm_runtime_get_sync(&sdev->sdev_gendev) < 0)
			why = "a disk does not wake up";
		else if (scsi_device_quiesce(sdev)) /* waits for all requests, and lets in no more */
			why = "a disk does not come to rest";
		else if (sdev->type == TYPE_DISK && synchronize_cache(sdev))
			why = "SYNCHRONIZE CACHE failed";
		else if (sdev->type == TYPE_DISK)
			++disks;
		if (why) {
			scsi_device_put(sdev);
			return why;
		}
	}
	return disks ? NULL : "no disk";
}

static const char *finish(struct ufs_hba *hba)
{
	const char *why = finish_disks(hba);

	if (why)
		return why;
	hba->dev_info.rtc_update_period = 0; /* the time of day, which the driver writes into the storage now and then */
	cancel_delayed_work_sync(&hba->ufs_rtc_update_work);
	flush_work(&hba->eeh_work);
	if (hba->auto_bkops_enabled)
		return "background operations are on";
	if (hba->ufshcd_state != UFSHCD_STATE_OPERATIONAL)
		return "the driver sees an error";
	if (hba->outstanding_reqs || hba->outstanding_tasks || ufshcd_readl(hba, REG_UTP_TRANSFER_REQ_DOOR_BELL) ||
	    ufshcd_readl(hba, REG_UTP_TASK_REQ_DOOR_BELL))
		return "the controller is busy";
	return NULL;
}

/*
 * The reason, for Debian after its next start (/var/lib/systemd/pstore/pmsg-ramoops-0): the console's part of that memory is
 * written over by macOS. pstore's part for messages of programs, which nothing uses: a mark, the next place, the size, the text
 */
#define NOTES_AT 0x4d0e0000 /* ramoops.mem_address + mem_size - pmsg_size, from the kernel's command line */
#define NOTES_MARK 0x43474244

static void leave_note(const char *why)
{
	u32 *notes = memremap(NOTES_AT, SZ_4K, MEMREMAP_WC);
	char text[80];
	int size = scnprintf(text, sizeof(text), "keep_ufs: normal shutdown: %s\n", why);

	if (!notes)
		return;
	if (notes[0] == NOTES_MARK) {
		memcpy(notes + 3, text, size);
		notes[1] = size;
		notes[2] = size;
		wmb();
	}
	memunmap(notes);
}

static void keep_shutdown(struct device *dev)
{
	struct scsi_device *sdev = to_scsi_device(dev);
	struct ufs_hba *hba = shost_priv(sdev->host);
	const char *why = "this is no kexec";

	if (kexec_now) {
		if (pm_runtime_get_sync(dev) < 0) {
			why = "the storage does not wake up";
		} else {
			ufshcd_hold(hba); /* clocks on, link awake */
			why = finish(hba);
			if (!why) {
				down(&hba->host_sem);
				hba->shutting_down = true; /* no commands through sysfs */
				up(&hba->host_sem);
				ufshcd_disable_irq(hba);
				pr_info("keep_ufs: all is written, and the storage stays on\n");
				return;
			}
			ufshcd_release(hba);
		}
	}
	pr_info("keep_ufs: normal shutdown: %s\n", why);
	if (kexec_now)
		leave_note(why);
	normal_shutdown(dev);
}

static int __init keep_ufs_init(void)
{
	struct device *host = bus_find_device_by_name(&platform_bus_type, NULL, "11270000.ufshci");
	struct ufs_hba *hba = host ? dev_get_drvdata(host) : NULL;
	int error;

	if (hba && hba->ufs_device_wlun)
		wlun = hba->ufs_device_wlun->sdev_gendev.driver;
	put_device(host);
	if (!wlun || !wlun->shutdown || strcmp(wlun->name, "ufs_device_wlun"))
		return -ENODEV;
	error = register_reboot_notifier(&notifier);
	if (error)
		return error;
	normal_shutdown = wlun->shutdown;
	wlun->shutdown = keep_shutdown;
	return 0;
}

static void __exit keep_ufs_exit(void)
{
	wlun->shutdown = normal_shutdown;
	unregister_reboot_notifier(&notifier);
}

module_init(keep_ufs_init);
module_exit(keep_ufs_exit);
MODULE_DESCRIPTION("Leave the UFS storage on for the next kernel");
MODULE_LICENSE("GPL");
