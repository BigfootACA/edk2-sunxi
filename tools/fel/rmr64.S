@ AArch32 FEL payload: point CPU0's AArch64 reset vector at the monitor
@ (BL31) and warm-reset into AArch64 via RMR. Assembled bytes are embedded
@ in sunxi_fel_boot.py (RMR64_PAYLOAD); rebuild with:
@   clang --target=armv7a-none-eabi -march=armv8-a -c rmr64.S -o rmr64.o
@   llvm-objcopy -O binary -j .text rmr64.o rmr64.bin
@
@ A733 UM p.270/277: CPU_SUBSYS_CTRL 0x08000000, CLU0_RVBARADDR0_L/H at
@ +0x1004/+0x1008.
@
@ Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.
@ SPDX-License-Identifier: GPL-2.0-or-later

	.arm
	.text
	.globl _start
_start:
	@ The BROM leaves CPU0's GIC-600 redistributor awake (GICR_WAKER = 0)
	@ and a warm reset does not reset the GIC; BL31 asserts that it is
	@ asleep (ChildrenAsleep set). Put it back to sleep.
	ldr	r0, gicr_waker
	ldr	r1, [r0]
	orr	r1, r1, #2		@ ProcessorSleep
	str	r1, [r0]
2:	ldr	r1, [r0]
	tst	r1, #4			@ ChildrenAsleep
	beq	2b

	ldr	r0, rvbar_l
	ldr	r1, entry
	str	r1, [r0]
	mov	r1, #0
	str	r1, [r0, #4]		@ RVBARADDR0_H
	dsb	sy
	isb	sy
	mrc	p15, 0, r0, c12, c0, 2	@ RMR
	orr	r0, r0, #3		@ AA64 | RR: warm reset into AArch64
	mcr	p15, 0, r0, c12, c0, 2
	isb	sy
1:	wfi
	b	1b
gicr_waker: .word 0x03460014	@ GICR_WAKER, CPU0 RD frame
rvbar_l: .word 0x08001004
entry:   .word 0x48000000		@ patched by the loader
