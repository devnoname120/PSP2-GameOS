/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Weak kernel import stubs for taihenForKernel.
 *
 * Copyright (C) 2026 shoui520
 *
 * Importing taihenForKernel with IMPORT_ATTR_WEAK (0x0008) ensures that
 * gameos.skprx always loads and starts cleanly even when ur0:gameos/taihen.skprx
 * is absent or fails to start. When gameos.skprx subsequently loads
 * ur0:gameos/taihen.skprx via gameosKernelLoadStartModule(), SceKernelModulemgr's
 * LoadcoreRegisterLibrary() automatically resolves these lost-client stubs
 * in place (patching each stub's first word to ARM `MOVW r12, #imm`).
 */

	.arch armv7a

	.equ VITALINK_STUB_FLAG_WEAK,      0x0008
	.equ VITALINK_STUB_ALIGN_POW2,     4

	.equ NID_LIB_TAIHEN_FOR_KERNEL,    0xCFE3E8C0

	.equ NID_TAI_GET_MODULE_INFO_K,    0x6E931197
	.equ NID_TAI_HOOK_FUNC_EXPORT_K,   0x45CCFFC0
	.equ NID_TAI_HOOK_RELEASE_K,       0xD22678CA
	.equ NID_TAI_INJECT_DATA_K,        0x9FA50038
	.equ NID_TAI_INJECT_RELEASE_K,     0x51BB3EC9

.macro DEFINE_WEAK_KERNEL_STUB sym, fn_nid
	.align VITALINK_STUB_ALIGN_POW2
	.global \sym
	.type \sym, %function
\sym:
	.word VITALINK_STUB_FLAG_WEAK
	.word NID_LIB_TAIHEN_FOR_KERNEL
	.word \fn_nid
	.align VITALINK_STUB_ALIGN_POW2
.endm

	.section .vitalink.fstubs.taihenForKernel, "ax", %progbits

	DEFINE_WEAK_KERNEL_STUB taiGetModuleInfoForKernel,      NID_TAI_GET_MODULE_INFO_K
	DEFINE_WEAK_KERNEL_STUB taiHookFunctionExportForKernel, NID_TAI_HOOK_FUNC_EXPORT_K
	DEFINE_WEAK_KERNEL_STUB taiHookReleaseForKernel,        NID_TAI_HOOK_RELEASE_K
	DEFINE_WEAK_KERNEL_STUB taiInjectDataForKernel,         NID_TAI_INJECT_DATA_K
	DEFINE_WEAK_KERNEL_STUB taiInjectReleaseForKernel,      NID_TAI_INJECT_RELEASE_K
