/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hdmi_cave.S - Thumb-2 warm-reset recovery cave for 3.60/3.65 os0:kd/hdmi.elf
 * (appended at seg0+0xc460, slack up to seg1 at 0x8100d000).
 *
 * Copyright (C) 2026 shoui520
 *
 * Called via bl from 0x81005622 (the sole caller of HdmiDeviceAD80244PowerOn).
 *
 * Across kscePowerRequestSoftReset() (Ernie powerReset), POWER_A1_HDMI and
 * POWER_A2_HDMI stay powered ON so the AD80244 HDMI transmitter remains awake
 * with latched interrupt flags from Stock OS. Because GPIO 0 port 13 (active-
 * low INT) is edge-triggered, a stuck-LOW INT line prevents HPD/EDID IRQs from
 * ever firing and leaves HDMI head 1 disabled (no signal on PDEL-1000 / Dolce).
 *
 * Fix: save MAIN interrupt masks 0x94..0x95 (preserving PS TV HDMI-CEC mask
 * bits across Main Power-Down), cycle AD80244 MAIN reg 0x41 = 0x50 (Power
 * Down), wait 5 ms, W1C-clear CEC/MAIN interrupt status registers 0x93, 0x96,
 * and 0x97 (0xFF), call stock HdmiDeviceAD80244PowerOn() (writes 0x41 = 0x10),
 * and restore 0x94..0x95 if any interrupt mask bits were previously enabled.
 */

	.syntax unified
	.arch armv7-a
	.thumb
	.section .text.cave, "ax", %progbits

	.equ HDMI_I2C_BUS,		1
	.equ AD80244_MAIN_ADDR,		0x7A
	.equ AD80244_REG_POWER,		0x41
	.equ AD80244_POWER_DOWN,	0x50
	.equ AD80244_REG_CEC_INTR,	0x93
	.equ AD80244_REG_INTR_EN1,	0x94
	.equ AD80244_REG_INTR_ST1,	0x96
	.equ AD80244_REG_INTR_ST2,	0x97
	.equ HDMI_RESET_DELAY_US,	5000

	.global _cave_start
	.thumb_func
_cave_start:
cave_hdmi_power_on:
	push	{r4, r5, r6, r7, r8, lr}
	sub	sp, #16			/* 8-byte aligned: [sp,#0]=len, [sp,#8]=val, [sp,#12]=saved 0x94..0x95 */

	mov	r8, r0			/* preserve HdmiDevice *device */
	movs	r4, #HDMI_I2C_BUS
	add	r5, sp, #8
	add	r6, sp, #12

	/* 1. Save MAIN interrupt enable registers 0x94..0x95 (reset by Main Power-Down) */
	movs	r3, #2
	str	r3, [sp, #0]		/* 5th arg: length = 2 */
	mov	r0, r4
	movs	r1, #AD80244_MAIN_ADDR
	movs	r2, #AD80244_REG_INTR_EN1
	mov	r3, r6
	bl	hdmi_i2c_read
	mov	r7, r0			/* r7 = read status (<0 on failure) */

	/* 2. Power down AD80244 (reg 0x41 = 0x50) so PowerOn gets a clean reset edge */
	str	r4, [sp, #0]		/* 5th arg: length = 1 */
	movs	r3, #AD80244_POWER_DOWN
	strb	r3, [r5, #0]
	mov	r0, r4
	movs	r1, #AD80244_MAIN_ADDR
	movs	r2, #AD80244_REG_POWER
	mov	r3, r5
	bl	hdmi_i2c_write

	/* 3. Wait 5 ms for power-down state machine to settle */
	movw	r0, #HDMI_RESET_DELAY_US
	blx	hdmi_delay_thread

	/* 4. W1C-clear latched CEC (0x93) and MAIN (0x96, 0x97) interrupt flags */
	movs	r3, #0xFF
	strb	r3, [r5, #0]

	str	r4, [sp, #0]
	mov	r0, r4
	movs	r1, #AD80244_MAIN_ADDR
	movs	r2, #AD80244_REG_CEC_INTR
	mov	r3, r5
	bl	hdmi_i2c_write

	str	r4, [sp, #0]
	mov	r0, r4
	movs	r1, #AD80244_MAIN_ADDR
	movs	r2, #AD80244_REG_INTR_ST1
	mov	r3, r5
	bl	hdmi_i2c_write

	str	r4, [sp, #0]
	mov	r0, r4
	movs	r1, #AD80244_MAIN_ADDR
	movs	r2, #AD80244_REG_INTR_ST2
	mov	r3, r5
	bl	hdmi_i2c_write

	/* 5. Call original HdmiDeviceAD80244PowerOn(device) (writes 0x41 = 0x10) */
	mov	r0, r8
	bl	hdmi_ad80244_power_on
	mov	r8, r0			/* preserve PowerOn return status */

	/* 6. Restore saved 0x94..0x95 masks (e.g. PS TV CEC IRQs in 0x95[5:0]) */
	cmp	r8, #0
	blt.n	.Ldone
	cmp	r7, #0
	blt.n	.Ldone
	ldrh	r3, [r6, #0]
	cbz	r3, .Ldone

	movs	r3, #2
	str	r3, [sp, #0]		/* 5th arg: length = 2 */
	mov	r0, r4
	movs	r1, #AD80244_MAIN_ADDR
	movs	r2, #AD80244_REG_INTR_EN1
	mov	r3, r6
	bl	hdmi_i2c_write

.Ldone:
	mov	r0, r8
	add	sp, #16
	pop	{r4, r5, r6, r7, r8, pc}
