/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mfdt_merge - merge the LK handoff tree into an embedded board tree.
 *
 * This file is deliberately free of kernel headers so the same code can be
 * compiled and fuzzed on the host (see host_test.c) and linked into the
 * kernel. Only libfdt is required.
 */
#include <linux/init.h>
#include <linux/types.h>

#include <linux/string.h>
#include <linux/kernel.h>

#include "mtk_embed_merge.h"

#define MFDT_MAX_MAP 128

struct mfdt_map {
	uint32_t old_ph;
	uint32_t new_ph;
};

#define MFDT_MAX_TOUCH 128
static const char *const mfdt_refprops[] = { "memory-region", "interconnects", "iommus" };
static bool __init mfdt_is_refprop(const char *n)
{
	size_t i;
	for (i = 0; i < sizeof(mfdt_refprops)/sizeof(mfdt_refprops[0]); i++)
		if (!strcmp(n, mfdt_refprops[i])) return true;
	return false;
}

struct mfdt_touch {
	char path[192];
	char name[40];
};

struct mfdt_ctx {
	void *dst;
	const void *lk;
	struct mfdt_map map[MFDT_MAX_MAP];
	int nmap;
	uint32_t next_ph;
	int added;
	int failed;
	int error;
	struct mfdt_touch touch[MFDT_MAX_TOUCH];
	int ntouch;
};

static int __init mfdt_status(struct mfdt_ctx *c, int ret)
{
	if (ret) {
		if (!c->error)
			c->error = ret;
		c->failed++;
	}
	return ret;
}

static void __init mfdt_record(struct mfdt_ctx *c, int off, const char *name);

static int __init mfdt_copy_props(struct mfdt_ctx *c, int lk_off, int d_off, bool skip_phandle)
{
	int poff, len, ret;
	const char *name;

	fdt_for_each_property_offset(poff, c->lk, lk_off) {
		const void *val = fdt_getprop_by_offset(c->lk, poff, &name, &len);

		if (!val)
			return mfdt_status(c, len);
		if (skip_phandle && (!strcmp(name, "phandle") || !strcmp(name, "linux,phandle")))
			continue;
		ret = mfdt_status(c, fdt_setprop(c->dst, d_off, name, val, len));
		if (ret)
			return ret;
		if (mfdt_is_refprop(name))
			mfdt_record(c, d_off, name);
	}
	return poff == -FDT_ERR_NOTFOUND ? 0 : mfdt_status(c, poff);
}

static void __init mfdt_record(struct mfdt_ctx *c, int off, const char *name)
{
	if (c->ntouch >= MFDT_MAX_TOUCH || strlen(name) >= sizeof(c->touch[0].name)) {
		mfdt_status(c, -FDT_ERR_NOSPACE);
		return;
	}
	if (mfdt_status(c, fdt_get_path(c->dst, off, c->touch[c->ntouch].path,
					sizeof(c->touch[0].path))))
		return;
	strcpy(c->touch[c->ntouch].name, name);
	c->ntouch++;
}

static int __init mfdt_copy_node(struct mfdt_ctx *c, int lk_off, int d_parent, const char *name)
{
	int d_off, ret;
	uint32_t ph;

	d_off = fdt_add_subnode(c->dst, d_parent, name);
	if (d_off < 0)
		return mfdt_status(c, d_off);
	ret = mfdt_copy_props(c, lk_off, d_off, true);
	if (ret)
		return ret;
	ph = fdt_get_phandle(c->lk, lk_off);
	if (ph) {
		uint32_t newph;

		if (c->nmap >= MFDT_MAX_MAP)
			return mfdt_status(c, -FDT_ERR_NOSPACE);
		if (c->next_ph > FDT_MAX_PHANDLE)
			return mfdt_status(c, -FDT_ERR_NOPHANDLES);
		newph = c->next_ph++;
		ret = mfdt_status(c, fdt_setprop_u32(c->dst, d_off, "phandle", newph));
		if (ret)
			return ret;
		c->map[c->nmap].old_ph = ph;
		c->map[c->nmap].new_ph = newph;
		c->nmap++;
	}
	/* copy children of this node recursively (plain properties only) */
	{
		int child;

		fdt_for_each_subnode(child, c->lk, lk_off) {
			const char *cn = fdt_get_name(c->lk, child, NULL);

			if (cn)
				mfdt_copy_node(c, child, d_off, cn);
		}
	}
	c->added++;
	return d_off;
}

/* Rewrite phandle references only inside properties we copied from LK. */
static void __init mfdt_fixup_refs(struct mfdt_ctx *c)
{
	static const char *const refprops[] = { "memory-region", "interconnects", "iommus" };
	int t;

	for (t = 0; t < c->ntouch; t++) {
		size_t i;

		for (i = 0; i < sizeof(refprops) / sizeof(refprops[0]); i++) {
			int len, j, d2;
			const void *val;
		uint32_t out[64];
			bool changed = false;

			if (strcmp(c->touch[t].name, refprops[i]))
				continue;
			d2 = fdt_path_offset(c->dst, c->touch[t].path);
			if (d2 < 0) {
				mfdt_status(c, d2);
				continue;
			}
			val = fdt_getprop(c->dst, d2, refprops[i], &len);
			if (!val || len < 4 || len % 4) {
				mfdt_status(c, val ? -FDT_ERR_BADVALUE : len);
				continue;
			}
			if (len / 4 > (int)(sizeof(out) / sizeof(out[0]))) {
				mfdt_status(c, -FDT_ERR_NOSPACE);
				continue;
			}
			for (j = 0; j < len / 4; j++) {
				uint32_t v = fdt32_to_cpu(((const uint32_t *)val)[j]);
				int k;

				out[j] = v;
				for (k = 0; k < c->nmap; k++)
					if (c->map[k].old_ph == v) {
						out[j] = c->map[k].new_ph;
						changed = true;
					}
			}
			if (changed) {
				uint32_t be[64];

				for (j = 0; j < len / 4; j++)
					be[j] = cpu_to_fdt32(out[j]);
				mfdt_status(c, fdt_setprop(c->dst, d2, refprops[i], be, len));
			}
		}
	}
}

static int __init mfdt_merge_reserved(struct mfdt_ctx *c)
{
	int lk_rm = fdt_path_offset(c->lk, "/reserved-memory");
	int d_rm = fdt_path_offset(c->dst, "/reserved-memory");
	int child;

	if (lk_rm < 0)
		return 0;
	if (d_rm < 0) {
		d_rm = fdt_add_subnode(c->dst, 0, "reserved-memory");
		if (d_rm < 0)
			return mfdt_status(c, d_rm);
	}
	fdt_for_each_subnode(child, c->lk, lk_rm) {
		const char *name = fdt_get_name(c->lk, child, NULL);
		int d_child;

		if (!name || strncmp(name, "mblock-", 7))
			continue;
		d_child = fdt_subnode_offset(c->dst, d_rm, name);
		if (d_child < 0) {
			mfdt_copy_node(c, child, d_rm, name);
		} else {
			/* same name: LK's reg/size wins */
			mfdt_copy_props(c, child, d_child, true);
		}
	}
	return 0;
}


/* LK injects memory-region on nodes that already exist in our tree (wifi@18000000).
 * Copy the raw value here; mfdt_fixup_refs() rewrites the phandle afterwards. */
static void __init mfdt_merge_memregions(struct mfdt_ctx *c)
{
	int off;
	char path[256];

	for (off = 0; off >= 0; off = fdt_next_node(c->lk, off, NULL)) {
		int len, d;
		const void *mr = fdt_getprop(c->lk, off, "memory-region", &len);

		if (!mr || len < 4 || len % 4)
			continue;
		if (fdt_get_path(c->lk, off, path, sizeof(path)))
			continue;
		d = fdt_path_offset(c->dst, path);
		if (d < 0)
			continue;
		if (!fdt_getprop(c->dst, d, "memory-region", NULL)) {
			if (!mfdt_status(c, fdt_setprop(c->dst, d, "memory-region", mr, len)))
				mfdt_record(c, d, "memory-region");
		}
	}
}

static int __init mfdt_merge_memory(struct mfdt_ctx *c)
{
	static const char *const props[] = { "reg", "mblock_info" };
	int lk = fdt_path_offset(c->lk, "/memory");
	int d = fdt_path_offset(c->dst, "/memory");
	size_t i;

	if (lk < 0 || d < 0)
		return 0;
	for (i = 0; i < sizeof(props) / sizeof(props[0]); i++) {
		int len;
		const void *v = fdt_getprop(c->lk, lk, props[i], &len);

		if (v)
			mfdt_status(c, fdt_setprop(c->dst, d, props[i], v, len));
	}
	return 0;
}

static int __init mfdt_merge_chosen(struct mfdt_ctx *c)
{
	int lk = fdt_path_offset(c->lk, "/chosen");
	int d = fdt_path_offset(c->dst, "/chosen");
	int poff;

	if (lk < 0)
		return 0;
	if (d < 0) {
		d = fdt_add_subnode(c->dst, 0, "chosen");
		if (d < 0)
			return mfdt_status(c, d);
	}
	fdt_for_each_property_offset(poff, c->lk, lk) {
		const char *name;
		const void *v;
		int len;

		v = fdt_getprop_by_offset(c->lk, poff, &name, &len);
		if (!v || len < 0)
			continue;
		/* ours wins: do not touch stdout-path; never import a foreign phandle */
		if (!strcmp(name, "stdout-path") || !strcmp(name, "linux,stdout-path") ||
		    !strcmp(name, "phandle") || !strcmp(name, "linux,phandle"))
			continue;
		mfdt_status(c, fdt_setprop(c->dst, d, name, v, len));
	}
	return 0;
}

static int __init mfdt_merge_node_props(struct mfdt_ctx *c, const char *path)
{
	int lk = fdt_path_offset(c->lk, path);
	int d = fdt_path_offset(c->dst, path);
	int poff;

	if (lk < 0 || d < 0)
		return 0;
	fdt_for_each_property_offset(poff, c->lk, lk) {
		const char *name;
		const void *v;
		int len;

		v = fdt_getprop_by_offset(c->lk, poff, &name, &len);
		if (!v || len < 0 || !strcmp(name, "phandle") || !strcmp(name, "linux,phandle"))
			continue;
		mfdt_status(c, fdt_setprop(c->dst, d, name, v, len));
	}
	return 0;
}

static void __init mfdt_merge_compatible_props(struct mfdt_ctx *c, const char *path,
					       const char *compatible,
					       const char *const *props, size_t count)
{
	int lk = fdt_path_offset(c->lk, path);
	int d = fdt_path_offset(c->dst, path);
	size_t i;

	if (lk < 0 || d < 0 ||
	    fdt_node_check_compatible(c->lk, lk, compatible) ||
	    fdt_node_check_compatible(c->dst, d, compatible))
		return;

	for (i = 0; i < count; i++) {
		const void *val;
		int len;

		val = fdt_getprop(c->lk, lk, props[i], &len);
		if (val)
			mfdt_status(c, fdt_setprop(c->dst, d, props[i], val, len));
	}
}

/* LK supplies trained geometry and DVFS steps for the installed DRAM. */
static void __init mfdt_merge_dram(struct mfdt_ctx *c)
{
	static const char *const dramc_props[] = {
		"dram_type", "support_ch_cnt", "ch_cnt", "rk_cnt", "mr_cnt",
		"freq_cnt", "rk_size", "mr", "freq_step",
	};
	static const char *const emicen_props[] = { "ch_cnt", "rk_cnt", "rk_size" };

	mfdt_merge_compatible_props(c, "/soc/dramc@10230000", "mediatek,mt6895-dramc",
				    dramc_props, ARRAY_SIZE(dramc_props));
	mfdt_merge_compatible_props(c, "/soc/emicen@10219000", "mediatek,mt6877-emicen",
				    emicen_props, ARRAY_SIZE(emicen_props));
}

static void __init mfdt_copy_whole(struct mfdt_ctx *c, const char *path)
{
	int lk = fdt_path_offset(c->lk, path);
	int d;

	if (lk < 0)
		return;
	d = fdt_path_offset(c->dst, path);
	if (d < 0) {
		const char *slash = strrchr(path, '/');
		int parent;

		if (!slash || slash == path)
			parent = 0;
		else {
			char pbuf[128];
			size_t n = slash - path;

			if (n >= sizeof(pbuf)) {
				mfdt_status(c, -FDT_ERR_NOSPACE);
				return;
			}
			memcpy(pbuf, path, n);
			pbuf[n] = 0;
			parent = fdt_path_offset(c->dst, pbuf);
			if (parent < 0) {
				mfdt_status(c, parent);
				return;
			}
		}
		mfdt_copy_node(c, lk, parent, slash ? slash + 1 : path);
	} else {
		mfdt_copy_props(c, lk, d, true);
	}
}

int __init mfdt_merge(void *dst, const void *lk, size_t capacity, struct mfdt_stats *st)
{
	/* The context is too large for the early boot stack. */
	static struct mfdt_ctx ctx __initdata = { };
	struct mfdt_ctx *c = &ctx;
	uint32_t maxph = 1;
	int off, ret;

	if (fdt_check_header(dst) || fdt_check_header(lk))
		return -1;
	if (fdt_open_into(dst, dst, capacity))
		return -2;

	memset(c, 0, sizeof(*c));
	c->dst = dst;
	c->lk = lk;

	for (off = 0; off >= 0; off = fdt_next_node(dst, off, NULL)) {
		uint32_t ph = fdt_get_phandle(dst, off);

		if (ph > maxph)
			maxph = ph;
	}
	if (maxph > FDT_MAX_PHANDLE)
		return -FDT_ERR_BADPHANDLE;
	c->next_ph = maxph + 1;

	mfdt_merge_memory(c);
	mfdt_merge_chosen(c);
	mfdt_merge_node_props(c, "/soc/mddriver");
	mfdt_merge_dram(c);
	mfdt_merge_reserved(c);
	mfdt_merge_memregions(c);
	mfdt_copy_whole(c, "/bootprof");
	mfdt_copy_whole(c, "/debug-kinfo");
	mfdt_copy_whole(c, "/firmware/android");
	mfdt_fixup_refs(c);

	ret = c->error;
	if (!ret)
		ret = fdt_pack(dst);
	if (!ret)
		ret = fdt_check_header(dst);
	if (st) {
		st->added = c->added;
		st->failed = c->failed;
		st->remapped = c->nmap;
	}
	return ret;
}
