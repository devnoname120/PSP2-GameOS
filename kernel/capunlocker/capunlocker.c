// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Stand-in for CapUnlocker.skprx
 *
 * GameOS builds CapUnlocker's unlocks into threadmgr.skprx and appmgr.skprx, so
 * the plugin itself is not needed. Some apps still look for a kernel module
 * named "CapUnlocker" and refuse to start without it. This module only provides
 * that name: it exports nothing and installs no hooks.
 */

#include <psp2kern/kernel/modulemgr.h>

static volatile int g_capunlocker_started = 0;

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));

int module_start(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	g_capunlocker_started = 1;
	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	g_capunlocker_started = 0;
	return SCE_KERNEL_STOP_SUCCESS;
}
