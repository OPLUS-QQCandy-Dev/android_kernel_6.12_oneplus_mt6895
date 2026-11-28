// SPDX-License-Identifier: GPL-2.0-only
/*
 * v3: embed a board DTB and merge LK's handoff tree into it at boot.
 * The merge logic lives in mtk_embed_merge.c, which is the *same* source used
 * by the host test (stage11/host), so what was validated on the host is what
 * runs in the kernel.
 */
#include <linux/acpi.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/libfdt.h>
#include <linux/of_fdt.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include <asm/memory.h>

#include "mtk_embed_dtb.h"
#include "mtk_embed_merge.h"

/* 2 MiB: 585 KiB merged result + slack */
#define MTK_BOARD_FDT_CAPACITY	SZ_2M
#define MTK_FDT_HEADROOM	SZ_256K

extern const u8 _binary_arch_arm64_kernel_board_embed_dtb_start[];
extern const u8 _binary_arch_arm64_kernel_board_embed_dtb_end[];

static u8 board_fdt[MTK_BOARD_FDT_CAPACITY] __aligned(8);

#ifdef CONFIG_MTK_EMBED_DTB_LK_FDT_DUMP
static u8 lk_fdt_copy[CONFIG_MTK_EMBED_DTB_LK_FDT_MAX_KB * 1024] __aligned(8);
static unsigned int lk_fdt_size;

static ssize_t mtk_lk_fdt_read(struct file *f, struct kobject *k,
			       struct bin_attribute *a, char *buf,
			       loff_t off, size_t count)
{
	if (off >= lk_fdt_size)
		return 0;
	if (off + count > lk_fdt_size)
		count = lk_fdt_size - off;
	memcpy(buf, lk_fdt_copy + off, count);
	return count;
}

static struct bin_attribute mtk_lk_fdt_attr = {
	.attr = { .name = "mtk_lk_fdt", .mode = 0444 },
	.read = mtk_lk_fdt_read,
};

static int __init mtk_lk_fdt_sysfs_init(void)
{
	if (!lk_fdt_size)
		return 0;
	mtk_lk_fdt_attr.size = lk_fdt_size;
	return sysfs_create_bin_file(kernel_kobj, &mtk_lk_fdt_attr);
}
late_initcall(mtk_lk_fdt_sysfs_init);

static void __init mtk_save_lk_fdt(const void *lk)
{
	int size;

	if (!lk || fdt_check_header(lk))
		return;
	size = fdt_totalsize(lk);
	if (size <= 0 || size > sizeof(lk_fdt_copy))
		return;
	memcpy(lk_fdt_copy, lk, size);
	lk_fdt_size = size;
	pr_info("MTK-DTB: saved LK FDT %d bytes -> /sys/kernel/mtk_lk_fdt\n", size);
}
#else
static void __init mtk_save_lk_fdt(const void *lk) { }
#endif

void __init mtk_embed_dtb_early_init(void)
{
	const void *lk_fdt = initial_boot_params;
	const u8 *emb = _binary_arch_arm64_kernel_board_embed_dtb_start;
	size_t emb_size = _binary_arch_arm64_kernel_board_embed_dtb_end - emb;
	struct mfdt_stats st;
	int ret;

	if (!acpi_disabled)
		return;

	mtk_save_lk_fdt(lk_fdt);
	pr_info("MTK-DTB: blob %zu bytes, buffer %zu\n", emb_size, sizeof(board_fdt));

	if (emb_size < sizeof(struct fdt_header) ||
	    emb_size > sizeof(board_fdt) - MTK_FDT_HEADROOM) {
		pr_err("MTK-DTB: blob does not fit, keeping LK FDT\n");
		return;
	}
	memcpy(board_fdt, emb, emb_size);
	if (fdt_check_header(board_fdt) || fdt_totalsize(board_fdt) > emb_size) {
		pr_err("MTK-DTB: invalid embedded blob, keeping LK FDT\n");
		return;
	}

	ret = mfdt_merge(board_fdt, lk_fdt, sizeof(board_fdt), &st);
	if (ret) {
		pr_err("MTK-DTB: merge failed %d, keeping LK FDT\n", ret);
		return;
	}
	/* The LK scan already supplied bootargs, the initrd, and memblock. */
	if (!early_init_dt_verify(board_fdt, __pa_symbol(board_fdt))) {
		pr_err("MTK-DTB: invalid merged blob, keeping LK FDT\n");
		return;
	}

	pr_info("MTK-DTB: runtime tree = embedded; added=%d failed=%d remapped=%d\n",
		st.added, st.failed, st.remapped);
}
