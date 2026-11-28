/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MTK_EMBED_MERGE_H
#define MTK_EMBED_MERGE_H

#include <linux/init.h>
#include <linux/libfdt.h>


struct mfdt_stats {
	int added;
	int failed;
	int remapped;
};

int __init mfdt_merge(void *dst, const void *lk, size_t capacity, struct mfdt_stats *st);

#endif
