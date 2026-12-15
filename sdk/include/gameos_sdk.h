/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameOS Booter SDK public header
 *
 * Copyright (C) 2026 shoui520
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef GAMEOS_PROFILE_DEFINED
#define GAMEOS_PROFILE_DEFINED

/*
 * GameOS boot profiles: 2-bit selection of the 26 MiB Venezia PhyCont
 * reservation and the SceNetPs networking stack.
 */
typedef enum GameosProfile {
	GAMEOS_PROFILE_DEFAULT         = 0,	/* 482 MiB Main,  1 MiB PhyCont, 24 MiB KD */
	GAMEOS_PROFILE_VENEZIA         = 1,	/* 457 MiB Main, 26 MiB PhyCont, 24 MiB KD */
	GAMEOS_PROFILE_NETWORK         = 2,	/* 480 MiB Main,  1 MiB PhyCont, 26 MiB KD, SceNetPs */
	GAMEOS_PROFILE_VENEZIA_NETWORK = 3,	/* 455 MiB Main, 26 MiB PhyCont, 26 MiB KD, SceNetPs */
	GAMEOS_PROFILE_COUNT           = 4,
} GameosProfile;

#endif /* GAMEOS_PROFILE_DEFINED */

/* SDK return codes (positive = already in GameOS, 0 = ok, negative = error) */
typedef enum GameosSdkErr {
	GAMEOS_SDK_ALREADY_IN_GAMEOS   =   1,	/* Caller is already running inside GameOS */
	GAMEOS_SDK_OK                  =   0,	/* Operation succeeded */
	GAMEOS_SDK_ERR_INVALID_ARG     =  -1,	/* Null pointer, empty path, or invalid struct size */
	GAMEOS_SDK_ERR_BAD_PROFILE     =  -2,	/* Profile value outside 0 .. GAMEOS_PROFILE_COUNT - 1 */
	GAMEOS_SDK_ERR_NOT_INSTALLED   =  -3,	/* Required ur0:gameos/ payloads are missing */
	GAMEOS_SDK_ERR_LOADER_INACTIVE =  -4,	/* ur0:tai/gameos_loader.skprx is not loaded */
	GAMEOS_SDK_ERR_TITLE_ID        =  -5,	/* Caller Title ID could not be resolved via SceAppMgr */
	GAMEOS_SDK_ERR_CFG_WRITE       =  -6,	/* Failed to write or sync ur0:gameos/boot.cfg */
	GAMEOS_SDK_ERR_BOOT_FAILED     =  -7,	/* gameosLoaderBoot() syscall returned an error */
	GAMEOS_SDK_ERR_CANCELED        =  -8,	/* User declined or canceled the confirmation dialog */
	GAMEOS_SDK_ERR_DIALOG_FAILED   =  -9,	/* Transient SceGxm or SceMsgDialog setup failed */
	GAMEOS_SDK_ERR_LOADER_OUTDATED = -10,	/* SAFE caller requires gameos_loader.skprx >= v1.1 */
	GAMEOS_SDK_ERR_UNSUPPORTED_FW  = -11,	/* Real Vita firmware is not 3.60 or 3.65 CEX/TOOL */
	GAMEOS_SDK_ERR_NO_PAYLOADS     = -12,	/* Bundled GameOS payload files were not found */
	GAMEOS_SDK_ERR_NO_PERMISSION   = -13,	/* Caller lacks ur0: write permission (build UNSAFE) */
	GAMEOS_SDK_ERR_INSTALL_IO      = -14,	/* I/O failure while installing GameOS payloads */
	GAMEOS_SDK_ERR_TAIHEN_CONFIG   = -15,	/* Failed to inspect, back up, or edit taiHEN config */
	GAMEOS_SDK_ERR_NO_MEM          = -16,	/* Memory allocation failed during install */
} GameosSdkErr;

/* Detailed GameOS installation and loader readiness states */
typedef enum GameosSdkInstallStatus {
	GAMEOS_SDK_STATUS_READY           = 0,	/* Profile payloads and kernel loader are ready */
	GAMEOS_SDK_STATUS_IN_GAMEOS       = 1,	/* Already executing inside GameOS */
	GAMEOS_SDK_STATUS_NOT_INSTALLED   = 2,	/* Required ur0:gameos/ payloads are missing */
	GAMEOS_SDK_STATUS_LOADER_INACTIVE = 3,	/* ur0:tai/gameos_loader.skprx is not active */
	GAMEOS_SDK_STATUS_BAD_PROFILE     = 4,	/* Invalid GameosProfile argument */
	GAMEOS_SDK_STATUS_LOADER_OUTDATED = 5,	/* Installed gameos_loader.skprx predates SAFE support */
} GameosSdkInstallStatus;

/* Bitflags for GameosSdkBootOptions::flags */
typedef enum GameosSdkBootFlags {
	GAMEOS_SDK_BOOT_FLAG_NONE          = 0u,
	GAMEOS_SDK_BOOT_FLAG_NO_DIALOG     = 1u << 0,	/* Suppress stock-OS SceCommonDialog prompts */
	GAMEOS_SDK_BOOT_FLAG_ALLOW_INSTALL = 1u << 1,	/* Opt-in: offer inline install if missing/outdated & payloads are bundled */
} GameosSdkBootFlags;

/* Bitflags for GameosSdkInstallOptions::flags */
typedef enum GameosSdkInstallFlags {
	GAMEOS_SDK_INSTALL_FLAG_NONE            = 0u,
	GAMEOS_SDK_INSTALL_FLAG_NO_DIALOG       = 1u << 0,	/* Headless install without SceMsgDialog prompts */
	GAMEOS_SDK_INSTALL_FLAG_EDIT_TAIHEN_CFG = 1u << 1,	/* In NO_DIALOG mode, also back up & edit taiHEN config */
	GAMEOS_SDK_INSTALL_FLAG_PROMPT_REBOOT   = 1u << 2,	/* Offer a Yes/No reboot prompt when loader is not active yet */
} GameosSdkInstallFlags;

/* Optional per-frame presentation hook for apps with an active SceGxm/VitaGL loop */
typedef void (*GameosSdkDialogPresentFn)(void *userdata);

/* Configuration block passed to gameosSdkBootEx() */
typedef struct GameosSdkBootOptions {
	uint32_t                 size;				/* Must equal sizeof(GameosSdkBootOptions) */
	GameosProfile            profile;			/* Target GameOS memory/driver profile */
	const char              *self_path;			/* NULL -> ux0:app/<TITLEID>/eboot.bin */
	const char              *game_name;			/* NULL -> resolved from SceAppMgr TITLE */
	uint32_t                 flags;				/* Bitwise OR of GameosSdkBootFlags */
	GameosSdkDialogPresentFn present_cb;		/* NULL -> SDK manages transient SceGxm presenter */
	void                    *present_userdata;	/* Opaque pointer forwarded to present_cb */
} GameosSdkBootOptions;

/* Configuration block passed to gameosSdkInstallEx() (opt-in installer, requires UNSAFE) */
typedef struct GameosSdkInstallOptions {
	uint32_t                 size;				/* Must equal sizeof(GameosSdkInstallOptions) */
	const char              *payload_dir;		/* NULL -> probes "app0:gameos_data", then "app0:data" */
	uint32_t                 flags;				/* Bitwise OR of GameosSdkInstallFlags */
	GameosSdkDialogPresentFn present_cb;		/* NULL -> SDK manages transient SceGxm presenter */
	void                    *present_userdata;	/* Opaque pointer forwarded to present_cb */
} GameosSdkInstallOptions;

/* Detailed outcome returned by gameosSdkInstallEx() */
typedef struct GameosSdkInstallResult {
	int  ok;					/* 1 if GameOS payloads and kernel loader were installed */
	int  copied_count;			/* Number of payload files copied to ur0:gameos/ */
	int  total_count;			/* Expected payload file count for detected FW/unit */
	int  loader_copied;			/* 1 if ur0:tai/gameos_loader.skprx was installed */
	int  taihen_ret;			/* 0 if ur0:gameos/taihen.skprx was cloned and patched */
	int  taihen_hits;			/* Number of config path strings patched in taihen.skprx */
	int  taihen_cfg_edited;		/* 1 if user's active taiHEN config.txt was edited */
	int  taihen_cfg_already;	/* 1 if gameos_loader.skprx was already under *KERNEL */
	int  reboot_required;		/* 1 if gameos_loader.skprx is not yet active in memory */
	char fw_tag[16];			/* Detected real firmware tag, e.g. "3.65" or "3.60-TOOL" */
	char taihen_cfg_path[64];	/* Active taiHEN config path (ux0:tai/config.txt or ur0:tai/config.txt) */
	char taihen_bak_path[96];	/* Backup path written in the taiHEN directory if edited */
	char error_msg[192];		/* Human-readable error detail when ok == 0 */
} GameosSdkInstallResult;

/* Active taiHEN config.txt state reported by gameosSdkInspectTaihenConfig() */
typedef struct GameosSdkTaihenConfigInfo {
	int  exists;				/* 1 if active config.txt already exists */
	int  uses_ux0;				/* 1 if ux0:tai/config.txt is active, 0 for ur0:tai/config.txt */
	int  has_kernel_section;	/* 1 if a *KERNEL section header exists */
	int  has_loader_entry;		/* 1 if an uncommented gameos_loader.skprx is under *KERNEL */
	int  loader_file_exists;	/* 1 if the skprx file referenced under *KERNEL exists on disk */
	char config_path[64];		/* Active config path ("ux0:tai/config.txt" or "ur0:tai/config.txt") */
	char dir_path[32];			/* Active taiHEN directory ("ux0:tai" or "ur0:tai") */
} GameosSdkTaihenConfigInfo;

/* Static metadata describing a GameOS profile */
typedef struct GameosSdkProfileInfo {
	GameosProfile profile;
	const char   *name;
	const char   *short_name;
	const char   *nsbl_path;
	const char   *bundle_path;
	const char   *config_path;
	uint32_t      main_mib;
	uint32_t      phycont_mib;
	uint32_t      kd_mib;
	uint32_t      cdram_mib;
	int           has_venezia;
	int           has_network;
} GameosSdkProfileInfo;

/* Zero-initializes a GameosSdkBootOptions struct and sets size + profile. */
static inline void gameosSdkBootOptionsInit(
	GameosSdkBootOptions *opt,
	GameosProfile profile)
{
	if (!opt)
		return;

	memset(opt, 0, sizeof(*opt));
	opt->size    = (uint32_t)sizeof(*opt);
	opt->profile = profile;
}

/* Zero-initializes a GameosSdkInstallOptions struct and sets size. */
static inline void gameosSdkInstallOptionsInit(GameosSdkInstallOptions *opt)
{
	if (!opt)
		return;

	memset(opt, 0, sizeof(*opt));
	opt->size = (uint32_t)sizeof(*opt);
}

/* Returns 1 when executing inside GameOS, 0 on stock Vita OS. */
int      gameosSdkIsGameOS(void);

/* Alias of gameosSdkIsGameOS(). */
int      gameosSdkIsRunningInGameOS(void);

/* Returns the GameOS runtime version inside GameOS, or 0 on stock Vita OS. */
uint32_t gameosSdkGetRuntimeVersion(void);

/* Returns 1 when gameos_loader.skprx is loaded on stock Vita OS, 0 otherwise. */
int      gameosSdkIsLoaderActive(uint32_t *out_version);

/* Populates metadata for profile; returns GAMEOS_SDK_OK or negative error. */
int      gameosSdkGetProfileInfo(GameosProfile profile, GameosSdkProfileInfo *out);

/* Returns 1 if all ur0:gameos/ payload files required by profile exist. */
int      gameosSdkIsProfileInstalled(GameosProfile profile);

/* Returns 1 if the default GameOS profile payload is installed in ur0:gameos/. */
int      gameosSdkIsInstalled(void);

/* Checks GameOS installation and kernel-loader readiness for profile. */
GameosSdkInstallStatus gameosSdkCheckInstallStatus(GameosProfile profile);

/*
 * Returns 1 if bundled GameOS installer payloads exist in payload_dir
 * (or in "app0:gameos_data" / "app0:data" when payload_dir is NULL).
 */
int      gameosSdkHasBundledPayloads(const char *payload_dir);

/*
 * Detects which taiHEN config.txt is active (ux0:tai/config.txt takes priority
 * when present; otherwise ur0:tai/config.txt) and checks whether
 * gameos_loader.skprx is already enabled under *KERNEL.
 */
int      gameosSdkInspectTaihenConfig(GameosSdkTaihenConfigInfo *out);

/*
 * Backs up the user's active taiHEN config.txt inside their taiHEN directory
 * (preserving any existing backup) and adds ur0:tai/gameos_loader.skprx under
 * *KERNEL. Requires UNSAFE homebrew permissions.
 */
int      gameosSdkConfigureTaihenConfig(
	GameosSdkTaihenConfigInfo *out_info,
	char *out_bak_path,
	size_t out_bak_sz,
	int *out_already);

/*
 * Opt-in GameOS installer matching the GameOS PAF app's "Install" action,
 * without requiring the standalone GameOS Manager VPK to be installed.
 *
 * Installs the firmware-matched (3.60 or 3.65, CEX or TOOL) payloads to
 * ur0:gameos/, installs ur0:tai/gameos_loader.skprx, clones and patches
 * taihen.skprx for isolated ur0:gameos/tai.txt, and (when dialogs are enabled)
 * prompts the user before backing up and editing their active taiHEN config.txt.
 *
 * Requires the calling executable to be built UNSAFE (extended filesystem access).
 */
int      gameosSdkInstallEx(
	const GameosSdkInstallOptions *opt,
	GameosSdkInstallResult *out_res);

/* Convenience wrapper around gameosSdkInstallEx() with default dialog options. */
int      gameosSdkInstall(const char *payload_dir);

/*
 * Configurable GameOS Booter entry point.
 *
 * Inside GameOS: returns GAMEOS_SDK_ALREADY_IN_GAMEOS (1) immediately without
 * ever invoking SceCommonDialog or SceGxm.
 *
 * On stock Vita OS (unless GAMEOS_SDK_BOOT_FLAG_NO_DIALOG is set): verifies
 * installation status, displays a stock-OS SceMsgDialog if GameOS is missing
 * or inactive/outdated (or offers inline installation when opted in via
 * GAMEOS_SDK_BOOT_FLAG_ALLOW_INSTALL and payloads are bundled), and displays a
 * Yes/No confirmation prompt before writing ur0:gameos/boot.cfg and triggering
 * the warm-reset into GameOS.
 */
int      gameosSdkBootEx(const GameosSdkBootOptions *opt);

/*
 * Convenience wrapper around gameosSdkBootEx() for an explicit SELF path.
 * Returns GAMEOS_SDK_ALREADY_IN_GAMEOS (1) when already inside GameOS.
 */
int      gameosSdkBootPath(const char *self_path, GameosProfile profile);

/*
 * Convenience wrapper around gameosSdkBootEx() that resolves the caller's
 * ux0:app/<TITLEID>/eboot.bin path and display title via SceAppMgr.
 * Returns GAMEOS_SDK_ALREADY_IN_GAMEOS (1) when already inside GameOS.
 */
int      gameosSdkBootSelf(GameosProfile profile);

#ifdef __cplusplus
}
#endif
