/* SPDX-License-Identifier: GPL-2.0-only
 *
 * board_dtb.S - embed a pre-merged board DTB into the kernel image.
 * v2: no build-time dtc; the DTB is a plain file in the tree (path from
 * CONFIG_MTK_EMBED_BOARD_DTB_PATH), copied to $(obj)/board-embed.dtb by a cp
 * rule and .incbin'ed here.
 */
	.section .rodata, "a"
	.balign 8
	.global _binary_arch_arm64_kernel_board_embed_dtb_start
	.global _binary_arch_arm64_kernel_board_embed_dtb_end
_binary_arch_arm64_kernel_board_embed_dtb_start:
	.incbin "arch/arm64/kernel/board-embed.dtb"
_binary_arch_arm64_kernel_board_embed_dtb_end:
	.balign 8
