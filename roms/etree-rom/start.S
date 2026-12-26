/*
 * etree-rom: start, exceptions and interrupts of the replacement boot ROM for the ESP8266 machine.
 * Written from public documents (Xtensa ISA, the MIT-licensed XTOS frame layout); no code of the chip's mask ROM.
 * Copyright (c) 2026 electronicstree.com
 * SPDX-License-Identifier: MIT
 */
#define F_PC 0x00
#define F_PS 0x04
#define F_SAR 0x08
#define F_A0 0x10
#define F_A2 0x14
#define F_A3 0x18
#define F_A4 0x1c
#define F_A5 0x20
#define F_CAUSE 0x4c
#define F_SIZE 0x100

    /* vectors: vecbase is 0x40000000 until the sketch sets its own */
    .section .vec.10, "ax"
1:  waiti 2
    _j 1b
    .section .vec.20, "ax"
    rfi 3
    .section .vec.30, "ax"
1:  waiti 15
    _j 1b
    .section .vec.50, "ax"
    wsr a0, excsave1
    _call0 user_vector
    .section .vec.70, "ax"
1:  waiti 15
    _j 1b

    .section .text.user_vector, "ax"
    .literal_position
    .align 4
user_vector:
    rsr a0, excsave1
    addmi a1, a1, -F_SIZE
    s32i a2, a1, F_A2
    s32i a3, a1, F_A3
    movi a3, 0x3fffc000
    rsr a2, exccause
    addx4 a3, a2, a3
    l32i a3, a3, 0
    s32i a4, a1, F_A4
    jx a3

    .section .text.rom_start, "ax"
    .literal_position
    .align 4
    .global rom_start
rom_start:
    movi a0, 0
    wsr a0, intenable
    movi a2, 0x40000000
    wsr a2, vecbase
    movi a2, 0x20               /* user mode, all interrupt levels open */
    wsr a2, ps
    rsync
    /* access rights of the 8 regions of 512 MB: nothing at address 0 (_memmap_cacheattr_wb_trapnull of the SDK) */
    movi a2, 0x2222211f
    movi a3, 0
    movi a4, 0x20000000
    movi a5, 8
4:  extui a6, a2, 0, 4
    witlb a6, a3
    wdtlb a6, a3
    isync
    dsync
    srli a2, a2, 4
    add a3, a3, a4
    addi a5, a5, -1
    bnez a5, 4b
    movi a1, 0x3ffffff0
    /* data of the ROM: copied to its place in the RAM, the rest is cleared */
    movi a2, _data_load
    movi a3, _data_start
    movi a4, _data_end
1:  l32i a5, a2, 0
    s32i a5, a3, 0
    addi a2, a2, 4
    addi a3, a3, 4
    bltu a3, a4, 1b
    movi a3, _bss_start
    movi a4, _bss_end
2:  s32i a0, a3, 0
    addi a3, a3, 4
    bltu a3, a4, 2b
    call0 rom_main
3:  waiti 0
    j 3b

    /* saves what the vector did not save; a1 = frame, a2 = cause */
    .macro save_all
    s32i a0, a1, F_A0
    s32i a2, a1, F_CAUSE
    .irp r, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    s32i a\r, a1, F_A2 + 4 * (\r - 2)
    .endr
    rsr a3, epc1
    s32i a3, a1, F_PC
    rsr a3, sar
    s32i a3, a1, F_SAR
    movi a3, 0x21               /* user mode, level 1, exceptions possible */
    xsr a3, ps
    rsync
    s32i a3, a1, F_PS
    .endm

    .section .text._xtos_l1int_handler, "ax"
    .literal_position
    .align 4
    .global _xtos_l1int_handler
_xtos_l1int_handler:
    save_all
    mov a2, a1
    call0 rom_interrupts
    j restore

    .section .text._xtos_c_wrapper_handler, "ax"
    .literal_position
    .align 4
    .global _xtos_c_wrapper_handler
    .global _xtos_cause3_handler
_xtos_cause3_handler:
    movi a2, 3
_xtos_c_wrapper_handler:
    save_all
    l32i a3, a1, F_CAUSE
    movi a4, 0x3fffc100
    addx4 a4, a3, a4
    l32i a4, a4, 0
    mov a2, a1
    beqz a4, 1f
    rsil a5, 0
    callx0 a4
1:  rsil a5, 1
    j restore

    .section .text.restore, "ax"
    .align 4
    .global restore
    .global _xtos_return_from_exc
restore:
    l32i a2, a1, F_SAR
    wsr a2, sar
_xtos_return_from_exc:
    l32i a2, a1, F_PS
    l32i a3, a1, F_PC
    wsr a2, ps                  /* EXCM is set in it: no interrupt from here on */
    rsync
    wsr a3, epc1
    l32i a0, a1, F_A0
    .irp r, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    l32i a\r, a1, F_A2 + 4 * (\r - 2)
    .endr
    rsync
    addmi a1, a1, F_SIZE
    rfe

    .section .text._xtos_syscall_handler, "ax"
    .align 4
    .global _xtos_syscall_handler
_xtos_syscall_handler:          /* not supported: goes on after the instruction, a2 = -1 */
    rsr a2, epc1
    addi a2, a2, 3
    wsr a2, epc1
    movi a2, -1
    l32i a3, a1, F_A3
    addmi a1, a1, F_SIZE
    rfe

    .section .text._xtos_unhandled_exception, "ax"
    .align 4
    .global _xtos_unhandled_exception
    .global _xtos_unhandled_interrupt
    .global _xtos_alloca_handler
_xtos_alloca_handler:
_xtos_unhandled_exception:
    mov a4, a2
    rsr a2, exccause
    rsr a3, epc1
    j rom_fatal
_xtos_unhandled_interrupt:
    ret

    .section .text._xtos_p_none, "ax"
    .align 4
    .global _xtos_p_none
_xtos_p_none:
    ret

    .macro fn name
    .section .text.\name, "ax"
    .literal_position
    .align 4
    .global \name
\name:
    .endm

    fn xthal_get_ccount
    rsr a2, ccount
    ret
    fn xthal_set_ccompare       /* (number, value) */
    bnez a2, 1f
    wsr a3, ccompare0
    esync
1:  ret
    fn xthal_get_ccompare
    rsr a2, ccompare0
    ret
    fn xthal_get_intread
    rsr a2, interrupt
    ret
    fn xthal_set_intclear
    wsr a2, intclear
    ret
    fn xthal_spill_registers_into_stack_nw
    movi a2, 0
    ret
    fn ets_intr_lock
    rsil a2, 3
    ret
    fn ets_intr_unlock
    rsil a2, 0
    ret
    fn _xtos_set_intlevel       /* returns the old PS */
    rsr a3, ps
    srli a4, a3, 4
    slli a4, a4, 4
    extui a2, a2, 0, 4
    or a4, a4, a2
    wsr a4, ps
    rsync
    mov a2, a3
    ret
    fn _xtos_set_min_intlevel
    rsr a3, ps
    extui a4, a3, 0, 4
    bgeu a4, a2, 1f
    srli a4, a3, 4
    slli a4, a4, 4
    or a4, a4, a2
    wsr a4, ps
    rsync
1:  mov a2, a3
    ret
    fn _xtos_restore_intlevel
    wsr a2, ps
    rsync
    ret
    fn __bswapsi2
    ssai 8
    srli a3, a2, 16
    src a3, a3, a2
    src a3, a3, a3
    src a2, a2, a3
    ret
    fn rom_missing              /* every ROM function that does not exist here: call0 rom_missing */
    addi a2, a0, -3
    movi a1, 0x3ffffff0
    j rom_missing_c
