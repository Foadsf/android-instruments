/* Forwarders for every export of ArcSoft's libdualcam_optical_zoom.so (32-bit ARM, softfp).
 *
 * FWD: tail call g_real[slot]; registers and stack are untouched, so any signature passes.
 * HOOK: save r0-r3 (the first four arguments), call dcvoz_hook(regs, slot) with regs pointing at
 * {r0, r1, r2, r3, r4, lr, caller stack args...}, restore, then tail call g_real[slot].
 * g_real is hidden, so the pc-relative offset is fixed at link time (no relocation). */
    .syntax unified
    .arm
    .text

.macro TAIL slot
    ldr r12, 1f
0:  add r12, pc, r12
    ldr r12, [r12, #(\slot * 4)]
    bx r12
1:  .word g_real - (0b + 8)
.endm

.macro FWD name, slot
    .globl \name
    .type \name, %function
    .align 2
\name:
    TAIL \slot
    .size \name, . - \name
.endm

.macro HOOK name, slot
    .globl \name
    .type \name, %function
    .align 2
\name:
    push {r0-r3, r4, lr}
    mov r0, sp
    mov r1, #\slot
    blx dcvoz_hook
    pop {r0-r3, r4, lr}
    TAIL \slot
    .size \name, . - \name
.endm

FWD  ARC_DCIOZ_GetInputCropROI, 0
FWD  ARC_DCIOZ_GetMetaData, 1
FWD  ARC_DCIOZ_GetVersion, 2
FWD  ARC_DCIOZ_GetZoomVal, 3
FWD  ARC_DCIOZ_Init, 4
FWD  ARC_DCIOZ_Process, 5
FWD  ARC_DCIOZ_SetImageSize, 6
FWD  ARC_DCIOZ_SetZoomList, 7
FWD  ARC_DCIOZ_Uninit, 8
FWD  ARC_DCOZ_DownScaleFloat, 9
FWD  ARC_DCVOZ_GetResultRectBaseOnTele, 10
FWD  ARC_DCVOZ_GetResultRectBaseOnWide, 11
FWD  ARC_DCVOZ_GetSwitchModePassParam, 12
FWD  ARC_DCVOZ_GetTeleRectBaseOnResult, 13
FWD  ARC_DCVOZ_GetVersion, 14
FWD  ARC_DCVOZ_GetWideRectBaseOnResult, 15
FWD  ARC_DCVOZ_GetZoomVal, 16
HOOK ARC_DCVOZ_Init, 17
HOOK ARC_DCVOZ_Process, 18
HOOK ARC_DCVOZ_SetPreviewSize, 19
FWD  ARC_DCVOZ_SetSwitchModePassParam, 20
FWD  ARC_DCVOZ_SetZoomList, 21
HOOK ARC_DCVOZ_Uninit, 22

    .section .note.GNU-stack, "", %progbits
