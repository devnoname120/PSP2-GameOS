// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GameOS kernel supervisor module
 *
 * Copyright (C) 2026 shoui520
 */

#include <stdarg.h>
#include <stdint.h>
#include <psp2kern/appmgr.h>
#include <psp2kern/ctrl.h>
#include <psp2kern/io/devctl.h>
#include <psp2kern/io/fcntl.h>
#include <psp2kern/io/stat.h>
#include <psp2kern/kernel/iofilemgr.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/processmgr.h>
#include <psp2kern/kernel/sysclib.h>
#include <psp2kern/kernel/threadmgr.h>
#include <psp2kern/kernel/threadmgr/event_flags.h>
#include <psp2kern/power.h>

#include "../../include/gameos_365_api.h"
#include "../../include/gameos_shared.h"
#include "crash.h"
#include "overlay.h"
#include "savestate.h"
#include "taihen_weak.h"

#define DEFAULT_TARGET_APP		"ux0:app/GMOS00000/memtest.self"
#define BOOT_CFG_PATH			"ur0:gameos/boot.cfg"
#define TAIHEN_MOD_PATH			"ur0:gameos/taihen.skprx"
#define CAPUNLOCKER_MOD_PATH		"ur0:gameos/kd/capunlocker.skprx"
#define TAIHEN_CFG_PATH			"ur0:gameos/tai.txt"
#define UR0_LOG_PATH			"ur0:gameos/gameos_log.txt"
#define UX0_LOG_PATH			"ux0:data/gameos_log.txt"

/* universal hardware escape hatch: L + PS + SELECT
 * Raw SceCtrl button-change callbacks report Vita physical L as SCE_CTRL_L1
 * (0x400), whereas DS3/DS4 L2 uses SCE_CTRL_LTRIGGER (0x100); accept either. */
#define ESCAPE_COMBO_BASE		(GAMEOS_CTRL_PSBUTTON | SCE_CTRL_SELECT)
#define ESCAPE_COMBO_L			(SCE_CTRL_L1 | SCE_CTRL_LTRIGGER)
#define ESCAPE_COMBO_MASK		(ESCAPE_COMBO_BASE | ESCAPE_COMBO_L)
#define ESCAPE_EVF_TRIGGER		0x00000001u
#define ESCAPE_EVF_STOP			0x00000002u

#define INVALID_UID				(-1)

enum {
	SUPERVISOR_OK             =  0,
	SUPERVISOR_ERR_NOT_FOUND  = -1,
	SUPERVISOR_ERR_NO_STORAGE = -2,
};

enum {
	MNT_ID_UX0                = 0x800,
	MNT_ID_UMA0               = 0xF00,
	VFS_FSTYPE_EXFAT          = 1,

	MODLIST_FLAGS_ALL         = 0xFF,
	PHYMEM_VISIBILITY_ALL     = 5,
	MAX_KERNEL_MODS           = 160,
	MAX_PROC_MODS             = 32,
	MAX_PROC_PIDS             = 32,
	MAX_PHYMEM_PARTS          = 32,
	MAX_PHYMEM_SEGS           = 16,

	TZ_COUNT                  = 122,
	TZ_INDEX_UTC              = 25,
	DST_OFFSET_MIN            = 60,

	GCD_POLL_TRIES            = 50,
	GCD_POLL_TRIES_HOST0      = 15,
	STOCK_UX0_POLL_TRIES      = 30,
	HOST0_STAT_POLL_TRIES     = 150,
	POLL_STEP_US              = 100 * 1000,
	POST_LAUNCH_LOG_TICKS     = 20,

	BOOT_SETTLE_US            = 600 * 1000,
	POWER_PUSH_TIME_US        = 500 * 1000,
	ESCAPE_FORCE_DELAY_US     = 1500 * 1000,
	FAIL_RESET_DELAY_US       = 3000 * 1000,
	BANNER_RESET_DELAY_US     = 1000 * 1000,
	EXIT_FLUSH_DELAY_US       = 150 * 1000,

	ESCAPE_THREAD_PRIO        = 0x20,
	ESCAPE_THREAD_STACK       = 0x1000,
	MAIN_THREAD_PRIO          = 0x60,
	MAIN_THREAD_STACK         = 0x4000,
};

typedef enum {
	EXIT_APP_ENDED    = 0,
	EXIT_OSD_REQUEST  = 1,
	EXIT_APP_CRASHED  = 2,
} ExitReason;

/* /CONFIG/DATE/time_zone index (0..121) -> UTC offset in minutes */
static const int16_t s_tz_offset_min[TZ_COUNT] = {
	-660, -660, -600, -540, -480, -480, -420, -420, -360, -360, -360, -300,
	-300, -300, -300, -300, -270, -240, -240, -240, -240, -210, -180, -180,
	 -60,    0,    0,    0,    0,    0,   60,   60,   60,   60,   60,   60,
	  60,   60,   60,   60,   60,   60,   60,   60,   60,   60,   60,   60,
	  60,   60,   60,   60,   60,   60,   60,   60,   60,   60,   60,   60,
	 120,  120,  120,  120,  120,  120,  120,  120,  120,  120,  120,  120,
	 120,  120,  180,  120,  120,  180,  180,  180,  180,  180,  210,  240,
	 240,  240,  240,  240,  270,  300,  300,  360,  330,  345,  360,  360,
	 420,  480,  480,  480,  480,  480,  480,  540,  540,  570,  600,  720,
	 720,  780, -420, -360, -360, -360, -240, -240, -180, -120, -120,  570,
	 600,  660,
};

/* resident descriptors referenced by SceIofilemgr after mount */
static GameosVfsMountData g_ux0_sd2vita = {
	.assignName         = "ux0:",
	.fsName             = "exfatux0",
	.blockdevName       = "sdstor0:gcd-pp-act-a",
	.blockdevNameNoPart = "sdstor0:gcd-lp-act-entire",
	.mntId              = MNT_ID_UX0,
};

static GameosVfsMountData g_ux0_sd2vita_entire = {
	.assignName         = "ux0:",
	.fsName             = "exfatux0",
	.blockdevName       = "sdstor0:gcd-lp-act-entire",
	.blockdevNameNoPart = NULL,
	.mntId              = MNT_ID_UX0,
};

static GameosVfsMountData g_uma0_xmc = {
	.assignName         = "uma0:",
	.fsName             = "exfatuma0",
	.blockdevName       = "sdstor0:xmc-lp-ign-userext",
	.blockdevNameNoPart = NULL,
	.mntId              = MNT_ID_UMA0,
};

static char              g_log_buf[8192];
static int               g_log_len          = 0;
static int               g_is_tool          = 0;
static int               g_ux0_ready        = 0;
static int               g_ux0_is_sd2vita   = 0;
static int               g_uma0_ready       = 0;
static int               g_has_net_ps       = 0;
static volatile int      g_exit_requested   = 0;
static volatile uint32_t g_resume_count     = 0;

/* TOOL host0: DevKit standby framebuffer state */
#define KMEM_TYPE_ROOT_NC_RW		0x10208006u
#define STANDBY_RGBA(r, g, b, a) \
	((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))
#define STANDBY_COL_BG				STANDBY_RGBA( 14,  18,  24, 255)
#define STANDBY_COL_CARD			STANDBY_RGBA( 20,  27,  38, 255)
#define STANDBY_COL_BORDER			STANDBY_RGBA( 52,  68,  92, 255)
#define STANDBY_COL_DIVIDER			STANDBY_RGBA( 36,  48,  64, 255)
#define STANDBY_COL_TEXT			STANDBY_RGBA(238, 244, 255, 255)
#define STANDBY_COL_MUTED			STANDBY_RGBA(140, 156, 180, 255)
#define STANDBY_COL_CYAN			STANDBY_RGBA(110, 198, 255, 255)
#define STANDBY_COL_MINT			STANDBY_RGBA(124, 212, 160, 255)
#define STANDBY_COL_YELLOW			STANDBY_RGBA(246, 204,  70, 255)

static SceUID             g_standby_fb_uid  = INVALID_UID;
static SceDisplayFrameBuf g_standby_fb;

/* suspend/resume sysevent & universal escape hatch state */
static SceUID            g_sysevent_uid     = INVALID_UID;
static SceUID            g_escape_evf       = INVALID_UID;
static SceUID            g_escape_tid       = INVALID_UID;
static int               g_escape_ctrl_slot = INVALID_UID;
static volatile int      g_escape_triggered = 0;

static void write_log_file(const char *path, const char *sync_dev)
{
	SceUID fd = ksceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return;

	ksceIoWrite(fd, g_log_buf, (SceSize)g_log_len);
	ksceIoClose(fd);
	ksceIoSync(sync_dev, 0);
}

static void log_flush(void)
{
	write_log_file(UR0_LOG_PATH, "ur0:");

	if (g_ux0_ready) {
		ksceIoMkdir("ux0:data", 0777);
		write_log_file(UX0_LOG_PATH, "ux0:");
	}
}

static void log_printf(const char *fmt, ...)
{
	if (g_log_len >= (int)sizeof(g_log_buf) - 1)
		return;

	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(
		g_log_buf + g_log_len,
		sizeof(g_log_buf) - (size_t)g_log_len,
		fmt, ap);
	va_end(ap);

	if (n <= 0)
		return;

	g_log_len += n;
	if (g_log_len >= (int)sizeof(g_log_buf))
		g_log_len = (int)sizeof(g_log_buf) - 1;
}

#define BUDGET_SCAN_START			0x10040
#define BUDGET_SCAN_END				0x100A0
#define BUDGET_KERNEL_PBASE			0x40200000u
#define BUDGET_CDRAM_SIZE_128M		0x08000000u
#define BUDGET_GAME_MIN_MAIN		0x19000000u	/* 400 MiB */

static SceUID g_budget_kernel = GAMEOS_BUDGET_KERNEL;
static SceUID g_budget_shell  = GAMEOS_BUDGET_SHELL;
static SceUID g_budget_game   = GAMEOS_BUDGET_GAME;

static void resolve_budget_uids(void)
{
	for (SceUID uid = BUDGET_SCAN_START; uid < BUDGET_SCAN_END; uid++) {
		GameosBudgetInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetBudgetInfo(uid, &info) != 0)
			continue;

		uint32_t main_base  = info.part[GAMEOS_BUDGET_PART_MAIN].pbase;
		uint32_t main_size  = info.part[GAMEOS_BUDGET_PART_MAIN].psize;
		uint32_t cdram_size = info.part[GAMEOS_BUDGET_PART_CDRAM].psize;

		if (info.count == 1u && main_base == BUDGET_KERNEL_PBASE)
			g_budget_kernel = uid;
		else if (info.count == 2u && cdram_size == BUDGET_CDRAM_SIZE_128M)
			g_budget_shell = uid;
		else if (info.count >= 4u && main_size >= BUDGET_GAME_MIN_MAIN &&
		         cdram_size == BUDGET_CDRAM_SIZE_128M)
			g_budget_game = uid;
	}

	gameos_overlay_set_game_budget(g_budget_game);
}

static void log_budget(const char *tag, SceUID bid)
{
	static const char *const slot_names[GAMEOS_BUDGET_PART_MAX] = {
		"MAIN", "CDIALOG", "PHYCONT", "RSV3", "RSV4", "CDRAM", "RSV6", "KEXTRA",
	};

	GameosBudgetInfo info;
	memset(&info, 0, sizeof(info));
	info.size = sizeof(info);

	int ret = gameosGetBudgetInfo(bid, &info);
	if (ret < 0) {
		log_printf("  [%s 0x%x] err=0x%08x\n", tag, bid, ret);
		return;
	}

	log_printf("  [%s 0x%x] count=%u\n", tag, bid, info.count);

	for (int i = 0; i < GAMEOS_BUDGET_PART_MAX; i++) {
		if (info.part[i].psize == 0)
			continue;

		uint32_t used_kb = (info.part[i].psize - info.part[i].freeSize) >> 10;
		log_printf(
			"    %-7s base=0x%08x size=%u KiB (%u MiB) free=%u KiB used=%u KiB\n",
			slot_names[i],
			info.part[i].pbase,
			info.part[i].psize >> 10,
			info.part[i].psize >> 20,
			info.part[i].freeSize >> 10,
			used_kb);
	}
}

static int blkdev_exists(const char *path)
{
	SceUID fd = ksceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return 0;

	ksceIoClose(fd);
	return 1;
}

static int find_iofilemgr_segments(
	uintptr_t *seg0_out,
	uintptr_t *seg1_out,
	size_t *seg1_sz_out)
{
	SceUID modids[MAX_KERNEL_MODS];
	SceSize num = MAX_KERNEL_MODS;

	int ret = gameosGetModuleList(SCE_KERNEL_PROCESS_ID, MODLIST_FLAGS_ALL, 1, modids, &num);
	if (ret < 0) {
		log_printf("[io] GetModuleList failed: 0x%08x\n", ret);
		return ret;
	}

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetModuleInfo(SCE_KERNEL_PROCESS_ID, modids[i], &info) != 0)
			continue;
		if (strcmp(info.module_name, "SceIofilemgr") != 0)
			continue;

		*seg0_out    = (uintptr_t)info.segments[0].vaddr;
		*seg1_out    = (uintptr_t)info.segments[1].vaddr;
		*seg1_sz_out = info.segments[1].memsz;
		return SUPERVISOR_OK;
	}

	log_printf("[io] SceIofilemgr not found in %u modules\n", (unsigned)num);
	return SUPERVISOR_ERR_NOT_FOUND;
}

static void wait_for_gcd_devices(int max_tries, int *has_part, int *has_entire, int *has_xmc)
{
	for (int tries = 0; tries < max_tries; tries++) {
		*has_part   = blkdev_exists("sdstor0:gcd-pp-act-a");
		*has_entire = blkdev_exists("sdstor0:gcd-lp-act-entire");
		*has_xmc    = blkdev_exists("sdstor0:xmc-lp-ign-userext");

		if (*has_part || *has_entire)
			return;

		ksceKernelDelayThread(POLL_STEP_US);
	}
}

static int wait_for_stock_ux0(void)
{
	SceIoStat st;

	for (int i = 0; i < STOCK_UX0_POLL_TRIES; i++) {
		if (ksceIoGetstat("ux0:", &st) >= 0) {
			g_ux0_ready = 1;
			log_printf("[storage] no GC-SD; using stock ux0:\n");
			return SUPERVISOR_OK;
		}
		ksceKernelDelayThread(POLL_STEP_US);
	}

	log_printf("[storage] ERROR: neither GC-SD nor stock ux0: became ready\n");
	return SUPERVISOR_ERR_NO_STORAGE;
}

static void find_mount_points(
	uintptr_t seg0,
	uintptr_t seg1,
	size_t seg1_sz,
	GameosMountPoint **ux0_out,
	GameosMountPoint **uma0_out)
{
	const void *orig_ux0     = (const void *)(seg0 + GAMEOS_IOFILEMGR_UX0_DATA_OFF);
	const void *orig_ux0_int = (const void *)(seg0 + GAMEOS_IOFILEMGR_UX0_INT_DATA_OFF);
	const void *orig_uma0    = (const void *)(seg0 + GAMEOS_IOFILEMGR_UMA0_DATA_OFF);

	*ux0_out  = NULL;
	*uma0_out = NULL;

	if (seg1_sz < sizeof(GameosMountPoint))
		return;

	for (size_t off = 0; off <= seg1_sz - sizeof(GameosMountPoint); off += sizeof(uint32_t)) {
		GameosMountPoint *mp = (GameosMountPoint *)(seg1 + off);

		if (mp->param.fsType != VFS_FSTYPE_EXFAT || mp->param.misc != mp->mountData)
			continue;

		if (mp->id == MNT_ID_UX0 && (mp->mountData == orig_ux0 || mp->mountData == orig_ux0_int))
			*ux0_out = mp;
		else if (mp->id == MNT_ID_UMA0 && mp->mountData == orig_uma0)
			*uma0_out = mp;
	}
}

static int redirect_mount(GameosMountPoint *mp, int id, GameosVfsMountData *data)
{
	mp->mountData  = data;
	mp->param.misc = data;
	return ksceIoMount(id, NULL, 0, 0, 0, 0);
}

static int setup_sd2vita_storage(int quick_poll)
{
	int has_part   = 0;
	int has_entire = 0;
	int has_xmc    = 0;

	wait_for_gcd_devices(
		quick_poll ? GCD_POLL_TRIES_HOST0 : GCD_POLL_TRIES,
		&has_part, &has_entire, &has_xmc);
	log_printf(
		"[storage] devices: gcd-pp-act-a=%d gcd-lp-act-entire=%d xmc=%d\n",
		has_part, has_entire, has_xmc);

	if (!has_part && !has_entire)
		return wait_for_stock_ux0();

	uintptr_t seg0 = 0;
	uintptr_t seg1 = 0;
	size_t seg1_sz = 0;

	int ret = find_iofilemgr_segments(&seg0, &seg1, &seg1_sz);
	if (ret < 0)
		return ret;

	GameosMountPoint *mp_ux0  = NULL;
	GameosMountPoint *mp_uma0 = NULL;
	find_mount_points(seg0, seg1, seg1_sz, &mp_ux0, &mp_uma0);

	log_printf(
		"[storage] iofilemgr seg0=0x%08x seg1=0x%08x mp_ux0=%p mp_uma0=%p\n",
		(unsigned)seg0, (unsigned)seg1, mp_ux0, mp_uma0);

	if (!mp_ux0) {
		log_printf("[storage] ERROR: could not locate MountPoint 0x%x\n", MNT_ID_UX0);
		return SUPERVISOR_ERR_NOT_FOUND;
	}

	int u0 = ksceIoUmount(MNT_ID_UX0, 0, 0, 0);
	int u1 = ksceIoUmount(MNT_ID_UX0, 1, 0, 0);
	log_printf("[storage] umount ux0: normal=0x%08x force=0x%08x\n", u0, u1);

	ret = redirect_mount(mp_ux0, MNT_ID_UX0, &g_ux0_sd2vita);
	log_printf("[storage] mount ux0: (gcd-pp-act-a/fallback) = 0x%08x\n", ret);

	/* partitionless exFAT fallback */
	if (ret < 0 && has_entire) {
		ret = redirect_mount(mp_ux0, MNT_ID_UX0, &g_ux0_sd2vita_entire);
		log_printf("[storage] mount ux0: (gcd-lp-act-entire) = 0x%08x\n", ret);
	}

	if (ret >= 0) {
		g_ux0_ready      = 1;
		g_ux0_is_sd2vita = 1;
	}

	if (mp_uma0 && has_xmc) {
		ksceIoUmount(MNT_ID_UMA0, 1, 0, 0);
		int m_uma = redirect_mount(mp_uma0, MNT_ID_UMA0, &g_uma0_xmc);
		if (m_uma >= 0)
			g_uma0_ready = 1;
		log_printf("[storage] mount uma0: (xmc) = 0x%08x\n", m_uma);
	}

	return ret;
}

static void read_boot_target(char *out, size_t out_sz)
{
	snprintf(out, out_sz, "%s", DEFAULT_TARGET_APP);

	SceUID fd = ksceIoOpen(BOOT_CFG_PATH, SCE_O_RDONLY, 0);
	if (fd < 0)
		return;

	char buf[256];
	int n = ksceIoRead(fd, buf, sizeof(buf) - 1);
	ksceIoClose(fd);
	if (n <= 0)
		return;

	buf[n] = '\0';

	char *s = buf;
	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
		s++;

	char *e = s;
	while (*e && *e != '\r' && *e != '\n')
		e++;
	while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
		e--;
	*e = '\0';

	if (s[0] != '\0')
		snprintf(out, out_sz, "%s", s);
}

static int init_rtc_timezone(void)
{
	int date_fmt = 0;
	int time_fmt = 1;
	int reg_tz   = TZ_INDEX_UTC;
	int dst      = 0;

	gameosRegMgrGetKeyInt("/CONFIG/DATE", "date_format", &date_fmt);
	gameosRegMgrGetKeyInt("/CONFIG/DATE", "time_format", &time_fmt);
	gameosRegMgrGetKeyInt("/CONFIG/DATE", "time_zone",   &reg_tz);
	gameosRegMgrGetKeyInt("/CONFIG/DATE", "summer_time", &dst);

	unsigned int vsh_date_fmt = 0;
	if (date_fmt == 1)
		vsh_date_fmt = 2;
	else if (date_fmt == 2)
		vsh_date_fmt = 1;

	unsigned int is_12h  = (time_fmt == 0) ? 1u : 0u;
	int          tz_min  = (reg_tz >= 0 && reg_tz < TZ_COUNT) ? (int)s_tz_offset_min[reg_tz] : 0;
	unsigned int dst_min = (dst == 1) ? DST_OFFSET_MIN : 0u;

	int ret = gameosRtcSetConf(vsh_date_fmt, is_12h, tz_min, dst_min);

	GameosDateTime dt;
	memset(&dt, 0, sizeof(dt));
	gameosRtcGetCurrentClockLocalTime(&dt);

	log_printf(
		"[rtc] reg_tz=%d utc_off=%d dst=%u fmt12h=%u setConf=0x%08x local=%04u-%02u-%02u %02u:%02u:%02u\n",
		reg_tz, tz_min, dst_min, is_12h, ret,
		dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);

	return (int)is_12h;
}

/* suspend/resume sysevent handler */

static int gameos_sys_event_handler(int resume, int eventid, void *args, void *opt)
{
	(void)args;
	(void)opt;

	uint32_t ev = (uint32_t)eventid;

	if (resume == 0 && ev == GAMEOS_SYSEVENT_SUSPEND_FLUSH) {
		gameos_overlay_on_suspend();
		if (g_ux0_ready)
			ksceIoSync("ux0:", 0);
		ksceIoSync("ur0:", 0);
		return 0;
	}

	if (resume == 0 && ev == GAMEOS_SYSEVENT_SUSPEND_COMMIT) {
		if (!g_is_tool)
			gameos_savestate_on_sysevent(0, eventid);
		return 0;
	}

	if (resume == 1 && ev == GAMEOS_SYSEVENT_RESUME_START) {
		if (!g_is_tool)
			gameos_savestate_on_sysevent(1, eventid);
		return 0;
	}

	if (resume == 1 && ev == GAMEOS_SYSEVENT_RESUME_COMPLETE) {
		g_resume_count++;
		gameos_overlay_on_resume();
		if (g_uma0_ready)
			gameosVfsNotifyDeviceStatus(MNT_ID_UMA0);
		if (!g_is_tool)
			gameos_savestate_on_sysevent(1, eventid);
		return 0;
	}

	return 0;
}

/* universal L + PS + SELECT hardware escape hatch */

static void escape_ctrl_cb(uint32_t buttons, uint32_t previous, void *arg)
{
	(void)previous;
	(void)arg;

	if ((buttons & ESCAPE_COMBO_BASE) != ESCAPE_COMBO_BASE)
		return;
	if ((buttons & ESCAPE_COMBO_L) == 0u)
		return;
	if (g_escape_triggered)
		return;

	g_escape_triggered = 1;

	/* Wake kernel-PID watchdog thread (guaranteed to pass ScePower PID check) */
	if (g_escape_evf >= 0)
		ksceKernelSetEventFlag(g_escape_evf, ESCAPE_EVF_TRIGGER);

	/* Best-effort immediate request when IRQ interrupted a kernel thread */
	kscePowerRequestColdReset();
}

static int escape_watchdog_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	SceUInt32 out_pat = 0;
	int ret = ksceKernelWaitEventFlag(
		g_escape_evf,
		ESCAPE_EVF_TRIGGER | ESCAPE_EVF_STOP,
		SCE_EVENT_WAITOR,
		&out_pat,
		NULL);
	if (ret < 0 || (out_pat & ESCAPE_EVF_STOP) != 0)
		return 0;

	/* Issue cold reset from kernel-PID thread context */
	kscePowerRequestColdReset();

	/* if ScePowerMain is wedged and did not cold-reset in 1.5s, force Syscon reset */
	ksceKernelDelayThread(ESCAPE_FORCE_DELAY_US);
	gameosSysconResetDevice();
	return 0;
}

static void start_escape_hatch(void)
{
	g_escape_triggered = 0;
	g_escape_evf       = ksceKernelCreateEventFlag("SceGameOSEscapeEvf", 0, 0, NULL);

	if (g_escape_evf >= 0) {
		g_escape_tid = ksceKernelCreateThread(
			"SceGameOSEscape",
			escape_watchdog_thread,
			ESCAPE_THREAD_PRIO,
			ESCAPE_THREAD_STACK,
			0, 0, NULL);
		if (g_escape_tid >= 0)
			ksceKernelStartThread(g_escape_tid, 0, NULL);
	}

	g_escape_ctrl_slot = gameosCtrlRegisterButtonCallback(
		ESCAPE_COMBO_MASK, escape_ctrl_cb, NULL, NULL);

	log_printf(
		"[escape] slot=%d evf=0x%08x thr=0x%08x combo=0x%08x\n",
		g_escape_ctrl_slot, g_escape_evf, g_escape_tid, ESCAPE_COMBO_MASK);
}

static void stop_escape_hatch(void)
{
	if (g_escape_ctrl_slot >= 0) {
		gameosCtrlUnregisterButtonCallback((unsigned int)g_escape_ctrl_slot);
		g_escape_ctrl_slot = INVALID_UID;
	}

	if (g_escape_evf >= 0)
		ksceKernelSetEventFlag(g_escape_evf, ESCAPE_EVF_STOP);

	if (g_escape_tid >= 0) {
		ksceKernelWaitThreadEnd(g_escape_tid, NULL, NULL);
		ksceKernelDeleteThread(g_escape_tid);
		g_escape_tid = INVALID_UID;
	}

	if (g_escape_evf >= 0) {
		ksceKernelDeleteEventFlag(g_escape_evf);
		g_escape_evf = INVALID_UID;
	}
}

static void osd_exit_cb(void)
{
	g_exit_requested = 1;
}

static void configure_power_for_gameos(void)
{
	/* enable native short-press POWER suspend/resume; keep idle timers off */
	int r0 = gameosPowerSetPrimarySwMode(GAMEOS_POWER_SW_MODE_PRESS_SUSPEND);
	int r1 = gameosPowerSetSecondarySwMode(0);
	int r2 = gameosPowerSetStandbyPushTime(POWER_PUSH_TIME_US);
	int t0 = gameosPowerSetIdleTimerInterval(0, 0);
	int t1 = gameosPowerSetIdleTimerInterval(1, 0);
	int t2 = gameosPowerSetIdleTimerInterval(2, 0);

	log_printf(
		"[power] swMode=(0x%x,0x%x) push=0x%x idleOff=(0x%x,0x%x,0x%x)\n",
		r0, r1, r2, t0, t1, t2);

	uint32_t gpu_core = 0;
	uint32_t gpu_mp   = 0;
	gameosPowerGetGpuClockFrequencyInternal(&gpu_core, &gpu_mp);
	log_printf(
		"[clock] arm=%d bus=%d gpu=%u/%u xbar=%d MHz\n",
		gameosPowerGetArmClockFrequency(),
		gameosPowerGetBusClockFrequency(),
		gpu_core,
		gpu_mp,
		gameosPowerGetGpuXbarClockFrequency());

	g_sysevent_uid = gameosKernelRegisterSysEventHandler(
		"SceGameOS", gameos_sys_event_handler, NULL);
	log_printf("[power] RegisterSysEventHandler uid=0x%08x\n", g_sysevent_uid);
}

static void log_all_phymemparts(void)
{
	SceUID uids[MAX_PHYMEM_PARTS];
	uint32_t count = 0;

	int ret = gameosGetPhyMemPartAll(PHYMEM_VISIBILITY_ALL, uids, sizeof(uids), &count);
	log_printf("[mem] PhyMemParts (ret=0x%08x count=%u):\n", ret, (unsigned)count);
	if (ret < 0)
		return;

	if (count > MAX_PHYMEM_PARTS)
		count = MAX_PHYMEM_PARTS;

	for (uint32_t i = 0; i < count; i++) {
		GameosPhyMemPartInfo pi;
		memset(&pi, 0, sizeof(pi));
		pi.size = sizeof(pi);

		if (gameosGetPhyMemPartInfoByID(uids[i], &pi) != 0)
			continue;

		uint32_t total = 0;
		uint32_t base  = (pi.segmentCount > 0) ? pi.segments[0].pbase : 0;
		uint32_t segs  = (pi.segmentCount < MAX_PHYMEM_SEGS) ? pi.segmentCount : MAX_PHYMEM_SEGS;

		for (uint32_t s = 0; s < segs; s++)
			total += pi.segments[s].psize;

		uint32_t used_kb = (total >= pi.freeSize) ? ((total - pi.freeSize) >> 10) : 0;
		log_printf(
			"  %-24s base=0x%08x size=%6uK used=%6uK free=%6uK minFree=%6uK\n",
			pi.name ? pi.name : "?",
			base,
			total >> 10,
			used_kb,
			pi.freeSize >> 10,
			pi.freeSizeMin >> 10);
	}
}

static void log_process_modules(SceUID pid)
{
	int pstatus = 0;
	int psret   = ksceKernelGetProcessStatus(pid, &pstatus);
	log_printf(
		"[proc] pid=0x%08x status_ret=0x%08x status=0x%08x\n",
		pid, psret, (unsigned)pstatus);

	SceUID modids[MAX_PROC_MODS];
	SceSize num = MAX_PROC_MODS;

	int mret = gameosGetModuleList(pid, MODLIST_FLAGS_ALL, 1, modids, &num);
	log_printf("[proc] modules: ret=0x%08x count=%u\n", mret, (unsigned)num);
	if (mret < 0)
		return;

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetModuleInfo(pid, modids[i], &info) != 0)
			continue;

		log_printf(
			"  mod[%02u] %-24s state=%u seg0=%p\n",
			(unsigned)i, info.module_name, (unsigned)info.state,
			info.segments[0].vaddr);
	}
}

static void log_kernel_plugins(void)
{
	SceUID modids[MAX_KERNEL_MODS];
	SceSize num = MAX_KERNEL_MODS;

	if (gameosGetModuleList(SCE_KERNEL_PROCESS_ID, MODLIST_FLAGS_ALL, 1, modids, &num) < 0)
		return;

	int has_tai = 0;
	int has_ku  = 0;
	int has_fd  = 0;
	int has_cap = 0;
	int has_net = 0;

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetModuleInfo(SCE_KERNEL_PROCESS_ID, modids[i], &info) != 0)
			continue;

		if (strcmp(info.module_name, "taihen") == 0)
			has_tai = 1;
		else if (strcmp(info.module_name, "kubridge") == 0)
			has_ku = 1;
		else if (strcmp(info.module_name, "FdFix") == 0)
			has_fd = 1;
		else if (strcmp(info.module_name, "CapUnlocker") == 0)
			has_cap = 1;
		else if (strcmp(info.module_name, "SceNetPs") == 0) {
			has_net      = 1;
			g_has_net_ps = 1;
		}
	}

	log_printf(
		"[kern] unit=%s modules=%u net_ps=%d taihen=%d kubridge=%d fdfix=%d capunlocker=%d\n",
		g_is_tool ? "TOOL" : "CEX",
		(unsigned)num, has_net, has_tai, has_ku, has_fd, has_cap);
}

/* TOOL host0: Target Manager standby screen and external process discovery */

static int is_host0_wait_target(const char *path)
{
	if (!path)
		return 0;

	return strcmp(path, GAMEOS_BOOT_CFG_HOST0_WAIT) == 0 ||
	       strcmp(path, "host0:/") == 0 ||
	       strcmp(path, "host0") == 0;
}

static int is_host0_file_target(const char *path)
{
	if (!path || is_host0_wait_target(path))
		return 0;

	return strncmp(path, "host0:", 6) == 0;
}

static void standby_fill_rect(
	const SceDisplayFrameBuf *fb,
	int x, int y, int w, int h,
	uint32_t col)
{
	if (x < 0) {
		w += x;
		x = 0;
	}
	if (y < 0) {
		h += y;
		y = 0;
	}
	if (x + w > (int)fb->width)
		w = (int)fb->width - x;
	if (y + h > (int)fb->height)
		h = (int)fb->height - y;
	if (w <= 0 || h <= 0)
		return;

	uint32_t *base = (uint32_t *)fb->base;
	for (int yy = 0; yy < h; yy++) {
		uint32_t *row = base + (uint32_t)(y + yy) * fb->pitch + (uint32_t)x;
		for (int xx = 0; xx < w; xx++)
			row[xx] = col;
	}
}

static void standby_draw_str(
	const SceDisplayFrameBuf *fb,
	int x, int y,
	uint32_t col,
	const char *s)
{
	uint32_t *base = (uint32_t *)fb->base;

	while (*s) {
		const uint8_t *glyph = gameos_overlay_font_glyph(*s++);
		for (int row = 0; row < 14; row++) {
			int py = y + row;
			if ((unsigned)py >= fb->height)
				continue;

			uint8_t bits = glyph[row];
			if (!bits)
				continue;

			uint32_t *dst = base + (uint32_t)py * fb->pitch;
			for (int cx = 0; cx < 8; cx++) {
				if ((bits & (0x80u >> cx)) == 0)
					continue;
				int px = x + cx;
				if ((unsigned)px < fb->width)
					dst[px] = col;
			}
		}
		x += 8;
	}
}

static void standby_draw_centered(
	const SceDisplayFrameBuf *fb,
	int y,
	uint32_t col,
	const char *s)
{
	int len = (int)strlen(s);
	int x   = ((int)fb->width - len * 8) >> 1;
	if (x < 8)
		x = 8;
	standby_draw_str(fb, x, y, col, s);
}

static void standby_render_screen(
	const SceDisplayFrameBuf *fb,
	const char *headline,
	const char *subline)
{
	int w = (int)fb->width;
	int h = (int)fb->height;

	standby_fill_rect(fb, 0, 0, w, h, STANDBY_COL_BG);

	int card_w = (w >= 800) ? 620 : (w - 24);
	int card_h = (h >= 400) ? 236 : (h - 32);
	int cx     = (w - card_w) >> 1;
	int cy     = (h - card_h) >> 1;

	standby_fill_rect(fb, cx,              cy,              card_w, card_h, STANDBY_COL_CARD);
	standby_fill_rect(fb, cx,              cy,              card_w, 1,      STANDBY_COL_BORDER);
	standby_fill_rect(fb, cx,              cy + card_h - 1, card_w, 1,      STANDBY_COL_BORDER);
	standby_fill_rect(fb, cx,              cy,              1,      card_h, STANDBY_COL_BORDER);
	standby_fill_rect(fb, cx + card_w - 1, cy,              1,      card_h, STANDBY_COL_BORDER);
	standby_fill_rect(fb, cx,              cy,              4,      card_h, STANDBY_COL_CYAN);

	uint32_t main_mb  = 0;
	uint32_t main_pa  = 0;
	uint32_t cdram_mb = 0;
	GameosBudgetInfo bi;
	memset(&bi, 0, sizeof(bi));
	bi.size = sizeof(bi);
	if (gameosGetBudgetInfo(g_budget_game, &bi) == 0) {
		main_mb  = bi.part[GAMEOS_BUDGET_PART_MAIN].psize  >> 20;
		main_pa  = bi.part[GAMEOS_BUDGET_PART_MAIN].pbase;
		cdram_mb = bi.part[GAMEOS_BUDGET_PART_CDRAM].psize >> 20;
	}

	uint32_t gpu_core = 0;
	uint32_t gpu_mp   = 0;
	gameosPowerGetGpuClockFrequencyInternal(&gpu_core, &gpu_mp);

	char budget_line[80];
	snprintf(
		budget_line, sizeof(budget_line),
		"Main: %u MiB @ 0x%08x  |  CDRAM: %u MiB  |  %d/%d/%u MHz",
		(unsigned)main_mb, (unsigned)main_pa, (unsigned)cdram_mb,
		gameosPowerGetArmClockFrequency(),
		gameosPowerGetBusClockFrequency(),
		(unsigned)gpu_core);

	standby_draw_centered(fb, cy + 24,  STANDBY_COL_CYAN,   "GameOS DevKit Mode (TOOL)");
	standby_fill_rect(fb, cx + 20, cy + 50, card_w - 40, 1, STANDBY_COL_DIVIDER);
	standby_draw_centered(fb, cy + 68,  STANDBY_COL_TEXT,   headline);
	standby_draw_centered(fb, cy + 94,  STANDBY_COL_MINT,   subline);
	standby_draw_centered(fb, cy + 128, STANDBY_COL_YELLOW, budget_line);
	standby_draw_centered(fb, cy + 154, STANDBY_COL_MUTED,  "DECI4P  |  host0:  |  Razor  |  Coredump active");
	standby_fill_rect(fb, cx + 20, cy + 184, card_w - 40, 1, STANDBY_COL_DIVIDER);
	standby_draw_centered(fb, cy + 200, STANDBY_COL_MUTED,  "[PS] GameOS Menu    |    [L + PS + SELECT] Exit to Stock OS");
}

static void standby_fb_present(const char *headline, const char *subline)
{
	int head = gameos_overlay_get_primary_head();

	if (g_standby_fb_uid < 0) {
		static const struct {
			uint32_t w;
			uint32_t h;
			uint32_t pitch;
			uint32_t alloc_sz;
		} modes[2] = {
			{ 960u, 544u, 960u, 0x200000u },
			{ 480u, 272u, 512u, 0x088000u },
		};

		for (int i = 0; i < 2; i++) {
			SceUID uid = gameosKernelAllocMemBlock(
				"SceGameOSDevKitFb", KMEM_TYPE_ROOT_NC_RW, modes[i].alloc_sz, NULL);
			if (uid < 0)
				continue;

			void *base = NULL;
			if (gameosKernelGetMemBlockBase(uid, &base) != 0 || !base) {
				gameosKernelFreeMemBlock(uid);
				continue;
			}

			memset(base, 0, modes[i].alloc_sz);
			memset(&g_standby_fb, 0, sizeof(g_standby_fb));
			g_standby_fb.size        = sizeof(g_standby_fb);
			g_standby_fb.base        = base;
			g_standby_fb.pitch       = modes[i].pitch;
			g_standby_fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
			g_standby_fb.width       = modes[i].w;
			g_standby_fb.height      = modes[i].h;
			g_standby_fb_uid         = uid;
			break;
		}
	}

	if (g_standby_fb_uid < 0 || !g_standby_fb.base)
		return;

	standby_render_screen(&g_standby_fb, headline, subline);
	for (int h = 0; h < 2; h++) {
		if (h != head && !g_is_tool)
			continue;
		gameosDisplaySetOwner(h, 1, SCE_KERNEL_PROCESS_ID);
		gameosDisplaySetOwner(h, 0, SCE_KERNEL_PROCESS_ID);
		gameosDisplaySetFrameBufInternal(h, 0, &g_standby_fb, SCE_DISPLAY_SETBUF_IMMEDIATE);
	}
	gameos_overlay_set_standby_fb(&g_standby_fb);
}

static void standby_fb_release(void)
{
	int head = gameos_overlay_get_primary_head();

	gameos_overlay_set_standby_fb(NULL);

	for (int h = 0; h < 2; h++) {
		if (h != head && !g_is_tool)
			continue;
		gameosDisplaySetOwner(h, 1, INVALID_UID);
		gameosDisplaySetOwner(h, 0, INVALID_UID);
	}

	if (g_standby_fb_uid >= 0) {
		gameosKernelFreeMemBlock(g_standby_fb_uid);
		g_standby_fb_uid = INVALID_UID;
	}
	memset(&g_standby_fb, 0, sizeof(g_standby_fb));
}

static SceUID find_active_user_process(void)
{
	void *proc_cls = NULL;
	if (gameosKernelFindClassByName("SceUIDProcessClass", &proc_cls) < 0 || !proc_cls)
		return INVALID_UID;

	SceUID pids[MAX_PROC_PIDS];
	int    num = 0;
	if (gameosGUIDGetUIDVectorByClass(proc_cls, PHYMEM_VISIBILITY_ALL, pids, MAX_PROC_PIDS, &num) < 0)
		return INVALID_UID;

	if (num > MAX_PROC_PIDS)
		num = MAX_PROC_PIDS;

	for (int i = 0; i < num; i++) {
		SceUID pid = pids[i];
		if (pid <= 0 || pid == SCE_KERNEL_PROCESS_ID)
			continue;

		int pstatus = 0;
		if (ksceKernelGetProcessStatus(pid, &pstatus) >= 0 &&
		    (uint32_t)pstatus != GAMEOS_PROCESS_STATE_EXITED)
			return pid;
	}

	return INVALID_UID;
}

static int wait_for_host0_file(const char *path)
{
	SceIoStat st;
	if (ksceIoGetstat(path, &st) >= 0)
		return 0;

	log_printf("[host0] waiting for '%s' (up to 15s)...\n", path);
	log_flush();

	standby_fb_present("Waiting for host0: connection...", path);

	uint32_t last_resumes = g_resume_count;
	for (int tries = 0; tries < HOST0_STAT_POLL_TRIES; tries++) {
		if (g_exit_requested)
			return -1;

		if (g_resume_count != last_resumes) {
			last_resumes = g_resume_count;
			standby_fb_present("Waiting for host0: connection...", path);
		}

		if (ksceIoGetstat(path, &st) >= 0) {
			log_printf("[host0] target became ready after %dms (size=%u)\n",
				   tries * 100, (unsigned)st.st_size);
			return 0;
		}

		ksceKernelDelayThreadCB(POLL_STEP_US);
	}

	log_printf("[host0] timed out waiting for '%s'\n", path);
	return -1;
}

static SceUID launch_target_app(
	const char *target_path,
	int storage_ret)
{
	log_printf("[launch] target='%s' storage_ret=0x%08x\n", target_path, storage_ret);

	if (is_host0_file_target(target_path)) {
		if (wait_for_host0_file(target_path) < 0)
			return INVALID_UID;
		gameos_overlay_on_suspend();
		standby_fb_release();
	}

	SceIoStat st;
	int sret = ksceIoGetstat(target_path, &st);
	log_printf("[launch] stat target: ret=0x%08x size=%u\n", sret, (unsigned)st.st_size);
	log_flush();

	GameosKernelProcessOpt opt;
	memset(&opt, 0, sizeof(opt));
	opt.size = sizeof(opt);

	SceUID pid = ksceAppMgrLaunchAppByPath(
		target_path, NULL, 0, 0, (const SceAppMgrLaunchParam *)&opt, NULL);
	log_printf("[launch] ksceAppMgrLaunchAppByPath -> pid/err=0x%08x\n", pid);
	log_flush();

	return pid;
}

static ExitReason wait_for_app_exit(SceUID pid)
{
	int ticks       = 0;
	int logged_post = 0;

	for (;;) {
		ksceKernelDelayThreadCB(POLL_STEP_US);
		ticks++;

		if (!logged_post && ticks >= POST_LAUNCH_LOG_TICKS) {
			logged_post = 1;
			log_printf("[mem] Post-launch (+2s) budgets:\n");
			log_budget("KERNEL", g_budget_kernel);
			log_budget("GAME",   g_budget_game);
			log_all_phymemparts();
			log_process_modules(pid);
			log_flush();
		}

		if (!g_is_tool && gameos_crash_is_pending()) {
			log_printf("[exit] app pid=0x%08x crashed -> invoking crash handler\n", pid);
			return EXIT_APP_CRASHED;
		}

		if (g_exit_requested) {
			log_printf("[exit] OSD exit requested (resumes=%u) -> cold reset\n", (unsigned)g_resume_count);
			return EXIT_OSD_REQUEST;
		}

		int pstatus = 0;
		int psret   = ksceKernelGetProcessStatus(pid, &pstatus);
		if (psret >= 0 && (uint32_t)pstatus != GAMEOS_PROCESS_STATE_EXITED)
			continue;

		if (!logged_post) {
			log_printf("[mem] Early-exit (ticks=%d) budgets:\n", ticks);
			log_budget("KERNEL", g_budget_kernel);
			log_budget("GAME",   g_budget_game);
			log_all_phymemparts();
		}

		log_printf(
			"[exit] app pid=0x%08x ended (ret=0x%08x st=%d resumes=%u)\n",
			pid, psret, pstatus, (unsigned)g_resume_count);
		return EXIT_APP_ENDED;
	}
}

static void run_devkit_host0_loop(void)
{
	log_printf("[host0] entering persistent DevKit Target Manager wait mode\n");
	log_flush();

	uint32_t launch_seq = 0;

	while (!g_exit_requested) {
		SceUID ext_pid = find_active_user_process();

		if (ext_pid <= 0) {
			gameos_overlay_set_app_pid(INVALID_UID);
			standby_fb_present(
				"Ready for host0: / Target Manager launch",
				"Launch an app from Visual Studio, ProDG, or psp2run");

			uint32_t last_resumes = g_resume_count;

			while (!g_exit_requested) {
				if (g_resume_count != last_resumes) {
					last_resumes = g_resume_count;
					standby_fb_present(
						"Ready for host0: / Target Manager launch",
						"Launch an app from Visual Studio, ProDG, or psp2run");
				}

				ext_pid = find_active_user_process();
				if (ext_pid > 0)
					break;

				ksceKernelDelayThreadCB(POLL_STEP_US);
			}

			if (g_exit_requested)
				break;

			/*
			 * Release standby FB to INVALID_UID (-1), never to ext_pid:
			 * ksceDisplaySetOwner(h, 0, pid) dereferences pid's Display PLS
			 * without a NULL check (display.skprx + 0x2984) if pid has not
			 * finished onProcessCreate yet. Releasing to -1 blanks the
			 * hardware layers cleanly and lets SceDisplay auto-claim owner
			 * when the app calls sceDisplaySetFrameBuf().
			 */
			gameos_overlay_on_suspend();
			standby_fb_release();
		}

		launch_seq++;
		char titleid[32];
		memset(titleid, 0, sizeof(titleid));
		gameosSysrootGetProcessTitleId(ext_pid, titleid, sizeof(titleid) - 1u);

		log_printf(
			"[host0] session #%u attached to pid=0x%08x title='%s'\n",
			(unsigned)launch_seq, ext_pid, titleid[0] ? titleid : "?");
		log_flush();

		gameos_overlay_set_app_pid(ext_pid);
		ExitReason reason = wait_for_app_exit(ext_pid);
		if (reason == EXIT_OSD_REQUEST) {
			gameos_overlay_show_exiting(ext_pid);
			log_flush();
			ksceKernelDelayThread(BANNER_RESET_DELAY_US);
			gameos_overlay_stop();
			return;
		}

		log_printf("[host0] session #%u ended; returning to DevKit Ready mode\n",
			   (unsigned)launch_seq);
		log_flush();
	}

	/* User requested Exit GameOS from standby screen */
	gameos_overlay_show_exiting(INVALID_UID);
	log_flush();
	ksceKernelDelayThread(BANNER_RESET_DELAY_US);
	standby_fb_release();
	gameos_overlay_stop();
}

static void log_tai_config_summary(void)
{
	SceUID fd = ksceIoOpen(TAIHEN_CFG_PATH, SCE_O_RDONLY, 0);
	if (fd < 0) {
		log_printf("[taihen] cfg=%s missing (0x%08x)\n", TAIHEN_CFG_PATH, fd);
		return;
	}

	char buf[512];
	int n = ksceIoRead(fd, buf, sizeof(buf) - 1);
	ksceIoClose(fd);
	if (n <= 0) {
		log_printf("[taihen] cfg=%s empty (rd=%d)\n", TAIHEN_CFG_PATH, n);
		return;
	}

	buf[n] = '\0';
	log_printf("[taihen] cfg=%s (%dB):", TAIHEN_CFG_PATH, n);

	int shown = 0;
	char *p   = buf;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		if (*p == '\0')
			break;

		char *e = p;
		while (*e && *e != '\r' && *e != '\n')
			e++;
		char saved = *e;
		*e = '\0';

		if (*p != '#' && *p != '*') {
			log_printf(" %s", p);
			shown++;
		}

		*e = saved;
		p  = saved ? (e + 1) : e;
	}

	if (shown == 0)
		log_printf(" (no plugins)");
	log_printf("\n");
}

static void load_isolated_taihen(void)
{
	if (gameos_taihen_is_linked()) {
		log_printf("[taihen] already linked at boot\n");
		return;
	}

	SceIoStat st;
	int sret = ksceIoGetstat(TAIHEN_MOD_PATH, &st);
	if (sret < 0 || st.st_size <= 0) {
		log_printf("[taihen] %s absent (0x%08x); continuing without taiHEN\n",
			   TAIHEN_MOD_PATH, sret);
		log_flush();
		return;
	}

	log_tai_config_summary();
	log_printf("[taihen] loading %s (%uB)...\n", TAIHEN_MOD_PATH, (unsigned)st.st_size);
	log_flush();

	int    status = 0;
	SceUID modid  = gameosKernelLoadStartModule(TAIHEN_MOD_PATH, 0, NULL, 0, NULL, &status);
	__sync_synchronize();

	log_printf(
		"[taihen] load mod=0x%08x status=0x%08x linked=%d\n",
		modid, status, gameos_taihen_is_linked());
	log_flush();
}

static int is_kernel_module_loaded(const char *name)
{
	SceUID modids[MAX_KERNEL_MODS];
	SceSize num = MAX_KERNEL_MODS;

	if (gameosGetModuleList(SCE_KERNEL_PROCESS_ID, MODLIST_FLAGS_ALL, 1, modids, &num) < 0)
		return 0;

	for (SceSize i = 0; i < num; i++) {
		SceKernelModuleInfo info;
		memset(&info, 0, sizeof(info));
		info.size = sizeof(info);

		if (gameosGetModuleInfo(SCE_KERNEL_PROCESS_ID, modids[i], &info) == 0 &&
		    strcmp(info.module_name, name) == 0)
			return 1;
	}

	return 0;
}

/*
 * CapUnlocker's unlocks are built into threadmgr.skprx and appmgr.skprx, but some
 * apps check that a kernel module with its name is running. Runs after taiHEN has
 * loaded its plugins, so a real CapUnlocker.skprx in tai.txt takes precedence.
 */
static void load_capunlocker_standin(void)
{
	if (is_kernel_module_loaded("CapUnlocker")) {
		log_printf("[capunlocker] plugin already loaded\n");
		return;
	}

	int    status = 0;
	SceUID modid  = gameosKernelLoadStartModule(CAPUNLOCKER_MOD_PATH, 0, NULL, 0, NULL, &status);
	log_printf("[capunlocker] built in; stand-in mod=0x%08x status=0x%08x\n", modid, status);
}

static int gameos_main_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	/* wait for sysstatemgr afterBoot() before mounting and launching */
	ksceKernelDelayThread(BOOT_SETTLE_US);

	g_is_tool = gameosSblAimgrIsTool() ? 1 : 0;

	resolve_budget_uids();
	log_printf("=== PS Vita GameOS Boot (%s) ===\n", g_is_tool ? "TOOL" : "CEX");
	start_escape_hatch();
	log_flush();

	load_isolated_taihen();
	load_capunlocker_standin();

	log_kernel_plugins();
	log_printf("[mem] Pre-launch budgets:\n");
	log_budget("KERNEL", g_budget_kernel);
	log_budget("SHELL",  g_budget_shell);
	log_budget("GAME",   g_budget_game);
	if (g_is_tool)
		log_all_phymemparts();
	log_flush();

	char target_path[256];
	memset(target_path, 0, sizeof(target_path));
	read_boot_target(target_path, sizeof(target_path));

	int host0_mode  = g_is_tool && (is_host0_wait_target(target_path) || is_host0_file_target(target_path));
	int storage_ret = setup_sd2vita_storage(host0_mode);
	int is_12h      = init_rtc_timezone();

	if (!g_is_tool) {
		uint32_t active_profile = g_has_net_ps ? GAMEOS_PROFILE_NETWORK : GAMEOS_PROFILE_DEFAULT;
		GameosBudgetInfo gbi;
		memset(&gbi, 0, sizeof(gbi));
		gbi.size = sizeof(gbi);
		if (gameosGetBudgetInfo(g_budget_game, &gbi) == 0 &&
		    gbi.part[GAMEOS_BUDGET_PART_PHYCONT].psize >= (16u * 1024u * 1024u))
			active_profile |= 1u;

		int ss_ret = gameos_savestate_init(
			g_ux0_is_sd2vita,
			active_profile,
			g_budget_kernel,
			g_budget_shell,
			g_budget_game,
			gameos_overlay_show_toast);
		log_printf("[savestate] init=%d sd2vita=%d profile=%u\n",
			   ss_ret, g_ux0_is_sd2vita, (unsigned)active_profile);

		gameos_overlay_set_callbacks(
			osd_exit_cb,
			(ss_ret == 0) ? gameos_savestate_save : NULL);
	} else {
		log_printf("[savestate] disabled on TOOL\n");
		gameos_overlay_set_callbacks(osd_exit_cb, NULL);
	}

	GameosOverlayLog ovl;
	gameos_overlay_start(is_12h, &ovl);
	log_printf(
		"[overlay] avcfg=%d dispOn=0x%08x vol=%d avls=%d brt=%u/%u head=%d hook=0x%08x buf=0x%08x thr=0x%08x\n",
		ovl.avconfig_found, ovl.avconfig_display_on_ret,
		ovl.init_vol, ovl.avls_enabled,
		(unsigned)ovl.init_brt, (unsigned)ovl.max_brt,
		ovl.primary_head, ovl.display_hook_uid, ovl.buf_uid, ovl.thread_uid);

	configure_power_for_gameos();
	if (!g_is_tool)
		gameos_crash_init();
	else
		log_printf("[crash] using native TOOL coredump + DECI4P\n");
	log_flush();

	/* Persistent TOOL Target Manager / host0: wait mode */
	if (g_is_tool && is_host0_wait_target(target_path)) {
		run_devkit_host0_loop();
		stop_escape_hatch();
		if (g_sysevent_uid >= 0) {
			gameosKernelUnregisterSysEventHandler(g_sysevent_uid);
			g_sysevent_uid = INVALID_UID;
		}
		kscePowerRequestColdReset();
		return 0;
	}

	SceUID pid = launch_target_app(target_path, storage_ret);
	if (pid < 0) {
		standby_fb_release();
		if (g_is_tool && is_host0_file_target(target_path) && !g_exit_requested) {
			log_printf("[host0] direct launch failed; falling back to DevKit Ready mode\n");
			log_flush();
			run_devkit_host0_loop();
		} else {
			log_printf("[exit] launch failed; cold-resetting to stock in 3s...\n");
			log_flush();
			if (!g_is_tool) {
				gameos_crash_shutdown();
				gameos_savestate_shutdown();
			}
			stop_escape_hatch();
			if (g_sysevent_uid >= 0) {
				gameosKernelUnregisterSysEventHandler(g_sysevent_uid);
				g_sysevent_uid = INVALID_UID;
			}
			gameos_overlay_stop();
			ksceKernelDelayThreadCB(FAIL_RESET_DELAY_US);
			kscePowerRequestColdReset();
			return 0;
		}
		stop_escape_hatch();
		if (g_sysevent_uid >= 0) {
			gameosKernelUnregisterSysEventHandler(g_sysevent_uid);
			g_sysevent_uid = INVALID_UID;
		}
		kscePowerRequestColdReset();
		return 0;
	}

	gameos_overlay_set_app_pid(pid);
	if (!g_is_tool)
		gameos_savestate_set_active_game(pid, target_path);

	ExitReason reason = wait_for_app_exit(pid);

	/* On TOOL, direct host0: launches stay in DevKit Ready mode after exit */
	if (g_is_tool && is_host0_file_target(target_path) && reason == EXIT_APP_ENDED) {
		log_printf("[host0] direct host0: app ended; entering DevKit Ready mode\n");
		log_flush();
		run_devkit_host0_loop();
		stop_escape_hatch();
		if (g_sysevent_uid >= 0) {
			gameosKernelUnregisterSysEventHandler(g_sysevent_uid);
			g_sysevent_uid = INVALID_UID;
		}
		kscePowerRequestColdReset();
		return 0;
	}

	if (reason == EXIT_APP_CRASHED && !g_is_tool) {
		gameos_overlay_on_suspend();
		gameos_crash_handle(g_ux0_ready, &g_exit_requested);
		char summary[192];
		gameos_crash_format_summary(summary, sizeof(summary));
		log_printf("%s", summary);
		gameos_crash_shutdown();
		log_flush();
		ksceKernelDelayThread(EXIT_FLUSH_DELAY_US);
	} else if (reason == EXIT_OSD_REQUEST) {
		if (!g_is_tool)
			gameos_crash_shutdown();
		gameos_overlay_show_exiting(pid);
		log_flush();
		ksceKernelDelayThread(BANNER_RESET_DELAY_US);
		gameos_overlay_stop();
	} else {
		if (!g_is_tool)
			gameos_crash_shutdown();
		gameos_overlay_stop();
		log_flush();
		ksceKernelDelayThread(EXIT_FLUSH_DELAY_US);
	}

	if (!g_is_tool)
		gameos_savestate_shutdown();
	stop_escape_hatch();
	if (g_sysevent_uid >= 0) {
		gameosKernelUnregisterSysEventHandler(g_sysevent_uid);
		g_sysevent_uid = INVALID_UID;
	}

	kscePowerRequestColdReset();
	return 0;
}

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));

int module_start(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	SceUID tid = ksceKernelCreateThread(
		"SceGameOSMain",
		gameos_main_thread,
		MAIN_THREAD_PRIO,
		MAIN_THREAD_STACK,
		0, 0, NULL);
	if (tid >= 0)
		ksceKernelStartThread(tid, 0, NULL);

	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp)
{
	(void)args;
	(void)argp;

	return SCE_KERNEL_STOP_SUCCESS;
}
