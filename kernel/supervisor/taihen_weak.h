/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Weak taihenForKernel linkage probe for GameOS supervisor
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>
#include <taihen.h>

/*
 * SceKernelModulemgr's StubLinkerLink() rewrites resolved kernel function
 * stubs to `MOVW r12, #lo; MOVT r12, #hi; BX r12`. Unresolved weak stubs stay
 * at `STUB_SUB_R12_PC_8` / `STUB_MOV_PC_0` / `STUB_MVN_R0_0` until
 * taihenForKernel is registered.
 */
#define GAMEOS_ARM_MOVW_R12_MASK		0xFFF0F000u
#define GAMEOS_ARM_MOVW_R12_OPCODE		0xE300C000u

static inline int gameos_taihen_stub_linked(const void *fn)
{
	const volatile uint32_t *insns = (const volatile uint32_t *)((uintptr_t)fn & ~1u);
	return (insns[0] & GAMEOS_ARM_MOVW_R12_MASK) == GAMEOS_ARM_MOVW_R12_OPCODE;
}

static inline int gameos_taihen_is_linked(void)
{
	return gameos_taihen_stub_linked((const void *)taiHookFunctionExportForKernel) &&
	       gameos_taihen_stub_linked((const void *)taiGetModuleInfoForKernel);
}
