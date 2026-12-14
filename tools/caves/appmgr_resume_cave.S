/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * appmgr_resume_cave.S - Thumb-2 cave for 3.60/3.65 bootimage/appmgr.elf.
 *
 * Copyright (C) 2026 shoui520
 *
 * Vector table:
 *   +0x00: cave_system_resume (called from _sceAppMgrSystemResume @ 0x8100a87c):
 *          Replays SceShell's post-resume audio, BGM, power-save, and display
 *          plane 0 restoration sequence before tail-calling updateActiveAppState().
 *          On entry, r9 holds &g_appmgrMainMutex ([r9, #0] = uid, [r9, #4] = owner).
 *
 *   +0x04: cave_notify_boot_complete (called from sceAppMgrLaunchAppForDebugger
 *          @ 0x8100cd1c, replacing `strb.w r3, [sp, #0xd2]`):
 *          Gates `request.notifyBootComplete` on `(opt->flags >> 31)` so
 *          deci4p_loadp launches (which set `opt->flags |= 0x80000000` and wait
 *          on `loadp.sema`) receive SceSysrootForDriver_421EFC96 notifications
 *          while GameOS supervisor launches (`opt->flags == 0`) do not overflow
 *          `loadp.sema`.
 *
 *   +0x08: cave_check_active_slot (called from setActiveApp @ 0x8100e8d8,
 *          replacing `bl 0x810030e8`):
 *          In shell-less mode (SceShell absent), sceAppMgrLoadExec reuses the
 *          caller's app slot (r7) in-place with foreground state == 2, then
 *          calls setActiveApp(r7) which calls findActiveSlot() (0x810030e8),
 *          sees r7 itself, returns 0x80803001, and panics at 0x8100ef24
 *          (LR = +0xef29). Returning 0 when active_slot == r7 lets
 *          setActiveApp() promote the new LoadExec child PID cleanly.
 */

    .syntax unified
    .arch armv7-a
    .thumb
    .section .text.cave, "ax", %progbits

    .global _cave_start
    .thumb_func
_cave_start:
    b.w     cave_system_resume          /* +0x00 */
    b.w     cave_notify_boot_complete   /* +0x04 */
    b.w     cave_check_active_slot      /* +0x08 */

    .thumb_func
cave_system_resume:
    push    {r4, lr}

    /* 1. Lock g_appmgrMainMutex and re-enable audio ports */
    ldr     r0, [r9, #0]
    movs    r1, #1
    movs    r2, #0
    blx     appmgr_lock_mutex
    cmp     r0, #0
    bne.n   .Lskip_audio_unlock

    blx     appmgr_get_thread_id
    str     r0, [r9, #4]

    movs    r0, #0
    bl      appmgr_set_audio_ports_disabled

    mov.w   r3, #-1
    ldr     r0, [r9, #0]
    movs    r1, #1
    str     r3, [r9, #4]
    blx     appmgr_unlock_mutex

.Lskip_audio_unlock:
    /* 2. Re-enable BGM */
    movs    r0, #1
    bl      appmgr_set_bgm_enabled

    /* 3. Clear power-save mode (refreshes audio ports & device arbitration) */
    movs    r0, #0
    movs    r1, #0
    bl      appmgr_set_power_save_mode_internal

    /* 4. Restore display plane 0 ownership to the foreground game */
    bl      appmgr_device_refresh_display

    /* 5. Tail-call updateActiveAppState() to resume the foreground process */
    pop     {r4, lr}
    b.w     appmgr_update_active_app_state

    .thumb_func
cave_notify_boot_complete:
    ldr     r3, [sp, #0x3c]             /* const SceKernelProcessOpt *opt */
    cbz     r3, .Lstore_notify
    ldr     r3, [r3, #4]                /* opt->flags */
    lsrs    r3, r3, #31                 /* 1 for deci4p_loadp, 0 for GameOS */
.Lstore_notify:
    strb.w  r3, [sp, #0xd2]             /* request.notifyBootComplete */
    bx      lr

    .thumb_func
cave_check_active_slot:
    push    {r4, lr}
    bl      appmgr_find_active_slot     /* 0x810030e8(&g_app_slots[0]) */
    cmp     r0, r7                      /* active foreground slot is r7 itself (LoadExec)? */
    it      eq
    moveq   r0, #0                      /* allow self-repromotion in shell-less mode */
    pop     {r4, pc}
