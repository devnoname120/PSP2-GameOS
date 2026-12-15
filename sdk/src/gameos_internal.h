/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Internal helpers shared between gameos_booter.c and gameos_install.c.
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stdint.h>
#include <psp2/message_dialog.h>

#include "../include/gameos_sdk.h"

typedef enum GameosSdkDialogChoice {
	GAMEOS_DIALOG_CHOICE_ERROR    = -1,
	GAMEOS_DIALOG_CHOICE_DECLINED =  0,
	GAMEOS_DIALOG_CHOICE_ACCEPTED =  1,
} GameosSdkDialogChoice;

/* Weak kernel syscall imports defined in gameos_stubs.S */
extern int      gameosLoaderGetRealFwVersion(uint32_t *out_fw);
extern int      gameosLoaderGetUnitType(uint32_t *out_is_tool);

int gameos_sdk_is_stub_linked(uintptr_t fn_addr);

GameosSdkDialogChoice gameos_sdk_run_msg_dialog(
	const char *message,
	SceMsgDialogButtonType button_type,
	GameosSdkDialogPresentFn present_cb,
	void *present_userdata);
