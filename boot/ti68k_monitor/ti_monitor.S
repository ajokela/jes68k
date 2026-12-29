| =====================================================================================================================
| JES-68K: lets the software of a 68000 calculator run on the board's MC68030.
|
| The calculator's software was written for the MC68000. The MC68030 runs the same instructions, with two differences
| that matter to it: reading the status register is not allowed to normal programs, and an exception leaves 8 or more
| bytes on the stack instead of 6. So all of the calculator's software, its supervisor part included, runs in the
| MC68030's user mode. Everything that touches the supervisor's state then ends up here, and this program answers as an
| MC68000 would: it keeps the second stack pointer, builds the 6-byte frames, and carries out MOVE to and from SR,
| ANDI/ORI/EORI to SR, MOVE USP, RTE, STOP and RESET. The interrupt mask is the real one, so interrupts arrive exactly
| when the calculator allows them. Nothing in the calculator's software is changed.
|
| Memory: this program lives at $80000000 (8 KB), seen only in supervisor mode. Supervisor accesses below $80000000 and
| all accesses in user mode reach the calculator, which decodes 24 address bits.
|   $80002000  long  read   the calculator's first stack pointer
|   $80002004  long  read   the calculator's first program counter
|   $80002008  byte  write  interrupt level that has been delivered: takes its request away
| =====================================================================================================================
        .cpu    68030
        .equ    IO,       0x80002000
        .equ    STACK,    0x80002000
        .equ    ADDR,     0x00FFFFFF        | what a 68000 drives onto its address pins
        .equ    SRBITS,   0x871F            | trace, interrupt mask, condition codes: the bits kept in the real SR
        .equ    REGS,     60                | D0-D7, A0-A6 on our stack; the processor's frame lies above
        .equ    F_SR,     REGS
        .equ    F_PC,     REGS+2
        .equ    F_VEC,    REGS+6

        .text
        .org    0
vectors:
        .long   STACK, start
        .long   fault, fault                | 2, 3: bus error, address error
        .long   other                       | 4: illegal instruction
        .long   format2, format2, format2   | 5-7: divide by zero, CHK, TRAPV
        .long   privilege                   | 8
        .long   format2                     | 9: trace
        .rept   15                          | 10-24: line A, line F, reserved
        .long   other
        .endr
        .rept   7                           | 25-31: interrupts
        .long   interrupt
        .endr
        .rept   224                         | 32-255: TRAP and the rest
        .long   other
        .endr

other_sp:  .long 0                          | the stack pointer that is not in use: USP while the calculator is in
                                            | supervisor mode, SSP while it is in user mode
super:     .byte 1                          | the calculator believes it is in supervisor mode
stopped:   .byte 0                          | it waits in STOP

        .align  4
start:
        lea     vectors(%pc),%a0
        movec   %a0,%vbr
        lea     super(%pc),%a0              | on the board this memory may have been used before
        clr.l   other_sp-super(%a0)
        move.w  #0x0100,(%a0)               | in supervisor mode, not stopped
        movea.l IO,%a0
        move.l  %a0,%usp
        clr.w   -(%sp)                      | format 0
        move.l  IO+4,-(%sp)
        move.w  #0x0700,-(%sp)
        rte

| ---------------------------------------------------------------------------------------------------------------------
| Exceptions that only have to be passed on
| ---------------------------------------------------------------------------------------------------------------------
format2:                                    | 12 bytes: take the address of the instruction out
        ori.w   #0x0700,%sr
        move.l  4(%sp),8(%sp)               | PC low word and vector word up by four bytes
        move.l  (%sp),4(%sp)                | SR and PC high word
        addq.l  #4,%sp
        andi.w  #0x0FFF,6(%sp)              | now a format 0 frame
other:
        ori.w   #0x0700,%sr
        movem.l %d0-%d7/%a0-%a6,-(%sp)
        move.w  F_VEC(%sp),%d0
        andi.w  #0x0FFF,%d0
deliver:                                    | registers saved, D0 = vector * 4
        move.w  F_SR(%sp),%d2
        jbsr    enter
leave:
        movem.l (%sp)+,%d0-%d7/%a0-%a6
        rte

| The calculator's exception: its SR and PC go onto its supervisor stack, the frame gets its vector's address and mask D2.
| Uses D1-D3, A0, A1. Called with one return address between SP and the saved registers.
enter:
        move.w  4+F_SR(%sp),%d1
        andi.w  #SRBITS,%d1
        move.l  %usp,%a0
        lea     super(%pc),%a1
        tst.b   (%a1)
        jne     1f
        st      (%a1)                       | it was in user mode: change stacks
        move.l  other_sp(%pc),%d3
        move.l  %a0,other_sp-super(%a1)
        movea.l %d3,%a0
        jra     2f
1:      ori.w   #0x2000,%d1
2:      subq.l  #6,%a0
        move.l  %a0,%usp
        move.l  %a0,%d3
        andi.l  #ADDR,%d3
        movea.l %d3,%a1
        move.w  %d1,(%a1)
        move.l  4+F_PC(%sp),2(%a1)
        andi.w  #0x0700,%d2
        move.w  %d2,4+F_SR(%sp)
        movea.w %d0,%a1
        move.l  (%a1),4+F_PC(%sp)
        clr.w   4+F_VEC(%sp)
        rts

| ---------------------------------------------------------------------------------------------------------------------
| Interrupts. A request stays until $80002008 is written, so one that arrives while we are at work here just waits.
| ---------------------------------------------------------------------------------------------------------------------
interrupt:
        ori.w   #0x0700,%sr
        btst    #5,(%sp)
        jne     3f
        movem.l %d0-%d7/%a0-%a6,-(%sp)
        move.w  F_VEC(%sp),%d0
        andi.w  #0x0FFF,%d0
        move.w  %d0,%d2
        lsr.w   #2,%d2
        subi.w  #24,%d2                     | level
        move.b  %d2,IO+8
        lsl.w   #8,%d2
        lea     stopped(%pc),%a0
        tst.b   (%a0)
        jeq     1f
        clr.b   (%a0)
        addq.l  #4,F_PC(%sp)                | go on after the STOP instruction
1:      jbsr    enter
        jra     leave
3:      ori.b   #7,(%sp)                    | came between an exception and our first instruction
        rte

| ---------------------------------------------------------------------------------------------------------------------
| Bus error and address error. A 68000 leaves 14 bytes: access type, address, instruction, SR, PC.
| ---------------------------------------------------------------------------------------------------------------------
fault:
        ori.w   #0x0700,%sr
        movem.l %d0-%d7/%a0-%a6,-(%sp)
        move.w  F_VEC(%sp),%d0
        move.l  F_PC(%sp),%d5               | address: an instruction fetch ...
        moveq   #0x12,%d7
        move.w  REGS+10(%sp),%d6            | special status word
        btst    #8,%d6
        jeq     1f
        move.l  REGS+16(%sp),%d5            | ... or a data access
        moveq   #0x11,%d7
        btst    #6,%d6
        jne     1f
        moveq   #0x01,%d7
1:      moveq   #32-8,%d3                   | format A has 32 bytes, format B 92
        btst    #12,%d0
        jeq     2f
        moveq   #92-8,%d3
2:      andi.w  #0x0FFF,%d0
        lea     F_VEC+2(%sp),%a0            | the first 8 bytes and our registers move to the upper end
        lea     (%a0,%d3.w),%a1
        moveq   #(REGS+8)/4-1,%d1
3:      move.l  -(%a0),-(%a1)
        dbra    %d1,3b
        movea.l %a1,%sp
        move.w  F_SR(%sp),%d2
        jbsr    enter
        move.l  %usp,%a0                    | the 8 bytes below SR and PC
        subq.l  #8,%a0
        move.l  %a0,%usp
        move.l  %a0,%d3
        andi.l  #ADDR,%d3
        movea.l %d3,%a1
        move.w  %d7,(%a1)
        move.l  %d5,2(%a1)
        clr.w   6(%a1)
        jra     leave

| ---------------------------------------------------------------------------------------------------------------------
| An instruction the MC68030 does not allow in user mode
| ---------------------------------------------------------------------------------------------------------------------
privilege:
        ori.w   #0x0700,%sr
        movem.l %d0-%d7/%a0-%a6,-(%sp)
        move.l  F_PC(%sp),%d0
        andi.l  #ADDR,%d0
        movea.l %d0,%a2                     | A2: next word of the instruction
        movea.l %a2,%a3                     | A3: its beginning
        move.w  (%a2)+,%d4
        move.w  %d4,%d5
        andi.w  #0xFFC0,%d5
        cmpi.w  #0x40C0,%d5
        jeq     from_sr                     | the only one a 68000 allows in user mode
        moveq   #11*4,%d0
        cmpi.w  #0xF000,%d4
        jcc     deliver                     | coprocessor instructions: line F
        cmpi.w  #0x46C0,%d5
        jeq     1f
        move.w  %d4,%d1
        andi.w  #0xFFF0,%d1
        cmpi.w  #0x4E60,%d1
        jeq     1f
        cmpi.w  #0x4E70,%d4
        jeq     1f
        cmpi.w  #0x4E72,%d4
        jeq     1f
        cmpi.w  #0x4E73,%d4
        jeq     1f
        move.w  %d4,%d1
        andi.w  #0xF5FF,%d1                 | ORI, ANDI, EORI to SR: $007C, $027C, $0A7C
        cmpi.w  #0x007C,%d1
        jeq     1f
        moveq   #4*4,%d0                    | not a 68000 instruction (MOVEC, MOVES)
        jra     deliver
1:      moveq   #8*4,%d0
        tst.b   super(%pc)
        jeq     deliver
        cmpi.w  #0x4E73,%d4
        jeq     do_rte
        cmpi.w  #0x46C0,%d5
        jeq     to_sr
        cmpi.w  #0x4E72,%d4
        jeq     do_stop
        jhi     done                        | cannot happen
        cmpi.w  #0x4E70,%d4
        jeq     done                        | RESET: nothing to reset
        cmpi.w  #0x4E60,%d4
        jcc     do_usp

        move.w  (%a2)+,%d3                  | ORI, ANDI, EORI
        jbsr    get_sr
        btst    #11,%d4
        jeq     2f
        eor.w   %d3,%d1
        jra     new_sr
2:      btst    #9,%d4
        jeq     3f
        and.w   %d3,%d1
        jra     new_sr
3:      or.w    %d3,%d1
        jra     new_sr

to_sr:
        jbsr    operand
        move.w  (%a1),%d1
new_sr: jbsr    set_sr
done:   move.l  %a2,%d0                     | go on after the instruction
        sub.l   %a3,%d0
        add.l   %d0,F_PC(%sp)
        jra     leave

from_sr:
        jbsr    operand
        jbsr    get_sr
        move.w  %d1,(%a1)
        jra     done

do_rte: move.l  %usp,%a0
        move.l  %a0,%d0
        andi.l  #ADDR,%d0
        movea.l %d0,%a1
        addq.l  #6,%a0
        move.l  %a0,%usp
        move.l  2(%a1),F_PC(%sp)
        move.w  (%a1),%d1
        jbsr    set_sr
        jra     leave

do_stop:                                    | the calculator stays on this instruction until an interrupt comes
        lea     stopped(%pc),%a0
        st      (%a0)
        move.w  (%a2),%d1
        jbsr    set_sr
        jra     leave

do_usp: moveq   #7,%d0
        and.w   %d4,%d0
        lea     other_sp(%pc),%a0
        btst    #3,%d4
        jeq     1f
        move.l  (%a0),%d1                   | MOVE USP,An
        cmpi.w  #7,%d0
        jeq     2f
        move.l  %d1,32(%sp,%d0.w*4)
        jra     done
2:      movea.l %d1,%a1
        move.l  %a1,%usp
        jra     done
1:      jbsr    address_register            | MOVE An,USP
        move.l  %a1,(%a0)
        jra     done

| ---------------------------------------------------------------------------------------------------------------------
| Subroutines; one return address lies between SP and the saved registers
| ---------------------------------------------------------------------------------------------------------------------
get_sr:                                     | D1 = SR as the calculator sees it
        move.w  4+F_SR(%sp),%d1
        andi.w  #SRBITS,%d1
        tst.b   super(%pc)
        jeq     1f
        ori.w   #0x2000,%d1
1:      rts

set_sr:                                     | from supervisor mode only
        move.w  %d1,%d2
        andi.w  #SRBITS,%d2
        move.w  %d2,4+F_SR(%sp)
        btst    #13,%d1
        jne     1f
        lea     super(%pc),%a0
        clr.b   (%a0)
        move.l  %usp,%a1
        move.l  other_sp(%pc),%d2
        move.l  %a1,other_sp-super(%a0)
        movea.l %d2,%a1
        move.l  %a1,%usp
1:      rts

address_register:                           | A1 = An, D0 = n
        move.l  %usp,%a1
        cmpi.w  #7,%d0
        jeq     1f
        movea.l 4+32(%sp,%d0.w*4),%a1
1:      rts

| A1 = place of the word operand that the low six bits of D4 describe; A2 moves past its extension words
operand:
        moveq   #7,%d0
        and.w   %d4,%d0
        move.w  %d4,%d1
        lsr.w   #3,%d1
        andi.w  #7,%d1
        jne     1f
        lea     4+2(%sp,%d0.w*4),%a1        | Dn: its low word in our saved registers
        rts
1:      cmpi.w  #7,%d1
        jeq     absolute
        moveq   #0,%d2                      | D2: what is added to An before use, D3: after
        moveq   #0,%d3
        cmpi.w  #3,%d1
        jne     2f
        moveq   #2,%d3
2:      cmpi.w  #4,%d1
        jne     3f
        moveq   #-2,%d2
3:      move.l  %usp,%a1
        cmpi.w  #7,%d0
        jeq     4f
        movea.l 4+32(%sp,%d0.w*4),%a1
        adda.l  %d2,%a1
        add.l   %a1,%d3
        move.l  %d3,4+32(%sp,%d0.w*4)
        jra     5f
4:      adda.l  %d2,%a1
        add.l   %a1,%d3
        movea.l %d3,%a0
        move.l  %a0,%usp
5:      cmpi.w  #5,%d1
        jcs     masked
        jne     indexed
displaced:
        adda.w  (%a2)+,%a1
masked: move.l  %a1,%d0
        andi.l  #ADDR,%d0
        movea.l %d0,%a1
        rts
indexed:                                    | d8(An,Xn): the 68000 knows no scale
        move.w  (%a2)+,%d2
        moveq   #0,%d0
        move.b  %d2,%d0
        extb.l  %d0
        adda.l  %d0,%a1
        moveq   #12,%d0
        move.w  %d2,%d3
        lsr.w   %d0,%d3                     | 0-7: D0-D7, 8-15: A0-A7
        move.l  %usp,%a0
        move.l  %a0,%d0
        cmpi.w  #15,%d3
        jeq     1f
        move.l  4(%sp,%d3.w*4),%d0
1:      btst    #11,%d2
        jne     2f
        ext.l   %d0
2:      adda.l  %d0,%a1
        jra     masked
absolute:
        cmpi.w  #1,%d0
        jeq     1f
        jcs     2f
        movea.l %a2,%a1
        cmpi.w  #3,%d0
        jcs     displaced                   | d16(PC)
        jeq     indexed                     | d8(PC,Xn)
        addq.l  #2,%a2                      | immediate value
        rts
1:      movea.l (%a2)+,%a1
        jra     masked
2:      movea.w (%a2)+,%a1
        jra     masked
