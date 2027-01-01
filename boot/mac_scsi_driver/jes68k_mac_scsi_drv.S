/*
 * JES-68K — 100% Open-Source MC68030 Classic Mac OS NCR 5380 SCSI Boot Driver
 * Installed automatically via synthesized Apple Partition Map when booting raw HFS
 * volumes (such as Mini vMac .dsk/.hfv images) on a real Macintosh IIci ROM!
 *
 * Registers on Boot Entry (called by Mac IIci ROM via JSR (A3)):
 *   D5.w = SCSI ID (0..6)
 *   A0   = Pointer to 512-byte Apple_HFS Partition Map block:
 *            +0x08 (long) = pmPyPartStart (start sector of HFS partition, e.g. 64)
 *            +0x0C (long) = pmPartBlkCnt  (sector count of HFS partition)
 *   A3   = Base address of this position-independent code in System Heap
 */
    .text
    .globl _start

_start:
    /* =========================================================================
     * 1. SCSI Boot Entry Point (offset 0x00)
     * ========================================================================= */
boot_entry:
    movem.l %d0-%d7/%a0-%a6, -(%sp)

    /* Record SCSI ID, HFS partition start sector, and block count (PC-relative) */
    lea     g_part_start(%pc), %a4
    move.l  0x08(%a0), (%a4)            /* g_part_start = pmPyPartStart */
    move.l  0x0C(%a0), 4(%a4)           /* g_part_count = pmPartBlkCnt  */
    move.w  %d5, 8(%a4)                 /* g_scsi_id    = D5            */

    /* Compute standard Apple SCSI driver refNum = ~(32 + scsi_id) = -33 for ID 0 */
    moveq   #32, %d4
    add.w   %d5, %d4                    /* D4 = unit number (32..38) */
    move.w  %d4, %d3
    not.w   %d3                         /* D3 = refNum (-33..-39) */

    /* Ensure Unit Table has room and allocate DCE via _DrvrInstall (0xA03D) */
    lea     drvr_hdr(%pc), %a0
    move.w  %d3, %d0
    .word   0xA03D                      /* _DrvrInstall */

    /* Populate DCE in Unit Table: UTableBase[unit * 4] -> DCtlHandle -> DCE* */
    movea.l 0x011C.w, %a2               /* UTableBase */
    lsl.w   #2, %d4
    movea.l (%a2, %d4.w), %a2           /* DCtlHandle */
    movea.l (%a2), %a2                  /* A2 = DCE* */
    lea     drvr_hdr(%pc), %a0
    move.l  %a0, 0x00(%a2)              /* dCtlDriver = direct Ptr (dRAMBased = 0) */
    move.w  #0x4F20, 0x04(%a2)          /* dNeedLock|Stat|Ctl|Writ|Read|dOpened */
    move.w  %d3, 0x18(%a2)              /* dCtlRefNum = refNum */

    /* Allocate 24-byte DrvQEl (4-byte status prefix + 20-byte DrvQEl) via _NewPtrSysClear */
    moveq   #24, %d0
    .word   0xA71E                      /* _NewPtrSysClear */
    tst.w   %d0
    bne.s   boot_done
    move.l  %a0, 12(%a4)                /* g_drvq_ptr = A0 (points to 4-byte prefix!) */

    /* Fill 4-byte status prefix: writeProt=0, diskInPlace=8 (fixed), installed=1, sides=0 */
    move.l  #0x00080100, (%a0)+         /* A0 now points to DrvQEl.qLink (+4) */
    move.w  #1, 4(%a0)                  /* qType = 1 (32-bit block count) */
    move.w  #8, 6(%a0)                  /* dQDrive = 8 (first SCSI drive) */
    move.w  %d3, 8(%a0)                 /* dQRefNum = refNum (-33) */
    clr.w   10(%a0)                     /* dQFSID = 0 (Apple HFS) */
    move.l  4(%a4), %d1                 /* D1 = pmPartBlkCnt */
    move.w  %d1, 12(%a0)                /* dQDrvSz  = low 16 bits */
    swap    %d1
    move.w  %d1, 14(%a0)                /* dQDrvSz2 = high 16 bits */

    /* Register drive with Mac OS Drive Queue via _AddDrive (0xA04E):
     *   A0 = &DrvQEl, D0 = (drvNum << 16) | (uint16_t)refNum */
    move.l  #0x00080000, %d0
    move.w  %d3, %d0
    .word   0xA04E                      /* _AddDrive */

boot_done:
    movem.l (%sp)+, %d0-%d7/%a0-%a6
    rts

    /* =========================================================================
     * 2. Standard Classic Mac OS DRVR Header
     * ========================================================================= */
    .align 2
drvr_hdr:
    .word   0x4F00                      /* drvrFlags: Lock|Stat|Ctl|Writ|Read */
    .word   0x0000                      /* drvrDelay */
    .word   0x0000                      /* drvrEMask */
    .word   0x0000                      /* drvrMenu  */
    .word   drvr_open   - drvr_hdr      /* drvrOpen   offset */
    .word   drvr_prime  - drvr_hdr      /* drvrPrime  offset */
    .word   drvr_ctl    - drvr_hdr      /* drvrCtl    offset */
    .word   drvr_status - drvr_hdr      /* drvrStatus offset */
    .word   drvr_close  - drvr_hdr      /* drvrClose  offset */
    .byte   11
    .ascii  ".JES68KSCSI"               /* with its length an even number of bytes */

    /* =========================================================================
     * 3. Driver Open & Close
     * ========================================================================= */
drvr_open:
drvr_close:
    moveq   #0, %d0
    rts

    /* =========================================================================
     * 4. Driver Prime (Block Read / Write via NCR 5380 SCSI READ(10)/WRITE(10))
     *    A0 = IOParam*, A1 = DCE*
     * ========================================================================= */
drvr_prime:
    movem.l %d1-%d7/%a2-%a5, -(%sp)

    move.l  0x24(%a0), %d5              /* D5 = ioReqCount (bytes) */
    clr.l   0x28(%a0)                   /* ioActCount = 0 */
    tst.l   %d5
    ble.w   prime_ok

    movea.l 0x20(%a0), %a2              /* A2 = ioBuffer */
    move.l  0x10(%a1), %d4              /* D4 = dCtlPosition (byte offset) */
    move.l  %d4, %d6
    lsr.l   #8, %d6
    lsr.l   #1, %d6                     /* D6 = relative sector (offset >> 9) */
    add.l   g_part_start(%pc), %d6      /* D6 = physical SCSI LBA */

    move.l  %d5, %d7
    lsr.l   #8, %d7
    lsr.l   #1, %d7                     /* D7 = total 512B sectors remaining */
    beq.w   prime_ok

    /* Determine Read (0x28) vs Write (0x2A) from ioTrap low byte (2=Read, 3=Write) */
    moveq   #0x28, %d3                  /* READ(10) */
    cmpi.b  #3, 0x07(%a0)
    bne.s   prime_loop
    moveq   #0x2A, %d3                  /* WRITE(10) */

prime_loop:
    tst.l   %d7
    beq.w   prime_finish

    /* Transfer up to 64 sectors (32 KB) per SCSI command */
    move.l  %d7, %d2
    cmpi.l  #64, %d2
    ble.s   prime_chunk_ok
    moveq   #64, %d2
prime_chunk_ok:
    /* Load NCR 5380 register base ($0C00) and Pseudo-DMA port ($0C08) — works in 24b & 32b! */
    movea.l 0x0C00.w, %a3               /* A3 = SCSIBase (NCR 5380 regs, stride 0x10) */
    movea.l 0x0C08.w, %a4               /* A4 = SCSIHsk  (NCR 5380 Pseudo-DMA port)   */

    /* Select SCSI Target ID = g_scsi_id (0 -> bit 0 = 0x01) */
    move.w  g_scsi_id(%pc), %d0
    moveq   #1, %d1
    lsl.b   %d0, %d1
    ori.b   #0x80, %d1                  /* Initiator ID 7 | Target ID */
    move.b  %d1, 0x00(%a3)              /* ODR = 0x81 */
    move.b  #0x05, 0x10(%a3)            /* ICR = SEL | DATA */
    move.b  #0x00, 0x10(%a3)            /* ICR = 0 (release SEL -> COMMAND phase!) */

    /* Send 10-byte READ(10) / WRITE(10) CDB via Pseudo-DMA (pure write, zero dummy read!) */
    moveq   #0, %d1
    move.b  %d3, (%a4)                  /* Byte 0: opcode (0x28 or 0x2A) */
    move.b  %d1, (%a4)                  /* Byte 1: flags */
    move.l  %d6, %d0
    rol.l   #8, %d0
    move.b  %d0, (%a4)                  /* Byte 2: LBA[31:24] */
    rol.l   #8, %d0
    move.b  %d0, (%a4)                  /* Byte 3: LBA[23:16] */
    rol.l   #8, %d0
    move.b  %d0, (%a4)                  /* Byte 4: LBA[15:8] */
    rol.l   #8, %d0
    move.b  %d0, (%a4)                  /* Byte 5: LBA[7:0] */
    move.b  %d1, (%a4)                  /* Byte 6: reserved */
    move.b  %d1, (%a4)                  /* Byte 7: count[15:8] (<= 64, always 0) */
    move.b  %d2, (%a4)                  /* Byte 8: count[7:0] */
    move.b  %d1, (%a4)                  /* Byte 9: control */

    /* Transfer D2 * 512 bytes = D2 * 128 longs */
    move.l  %d2, %d1
    lsl.l   #7, %d1                     /* D1 = count * 128 longs */
    subq.l  #1, %d1
    cmpi.b  #0x2A, %d3
    beq.s   prime_wr_loop

prime_rd_loop:
    move.l  (%a4), (%a2)+
    dbra    %d1, prime_rd_loop
    bra.s   prime_status

prime_wr_loop:
    move.l  (%a2)+, (%a4)
    dbra    %d1, prime_wr_loop

prime_status:
    /* Consume Status byte + Message In byte -> returns SCSI bus to BUS_FREE */
    tst.b   (%a4)                       /* Status (0x00 GOOD) */
    tst.b   (%a4)                       /* Message In (0x00 COMPLETE) */

    add.l   %d2, %d6                    /* Advance LBA */
    sub.l   %d2, %d7                    /* Decrement remaining sectors */
    bra.w   prime_loop

prime_finish:
    move.l  %d5, 0x28(%a0)              /* ioActCount = ioReqCount */
    add.l   %d5, 0x10(%a1)              /* dCtlPosition += ioReqCount */

prime_ok:
    moveq   #0, %d0
    movem.l (%sp)+, %d1-%d7/%a2-%a5
    btst    #9, 0x06(%a0)               /* noQueueBit (immediate)? */
    bne.s   prime_imm
    move.l  0x08FC.w, -(%sp)            /* Tail-jump JIODone without clobbering A2 */
    rts
prime_imm:
    move.w  %d0, 0x10(%a0)
    rts

    /* =========================================================================
     * 5. Driver Control (A0 = CntrlParam*, A1 = DCE*)
     * ========================================================================= */
drvr_ctl:
    move.w  0x1A(%a0), %d1              /* csCode */
    cmpi.w  #1, %d1                     /* KillIO -> return directly! */
    beq.s   ctl_killio
    cmpi.w  #5, %d1                     /* Verify */
    beq.s   ctl_ok
    cmpi.w  #6, %d1                     /* Format */
    beq.s   ctl_ok
    cmpi.w  #65, %d1                    /* accRun */
    beq.s   ctl_ok
    cmpi.w  #23, %d1                    /* ReturnDriveInfo */
    beq.s   ctl_drvinfo
    cmpi.w  #21, %d1                    /* ReturnDriveIcon: the picture of the drive */
    beq.s   ctl_icon
    cmpi.w  #22, %d1                    /* ReturnMediaIcon: the picture of the disk in it */
    beq.s   ctl_icon
    moveq   #-17, %d0                   /* controlErr */
    bra.s   ctl_done
ctl_icon:                               /* without an answer the Finder shows the disk as a document */
    pea     g_icon(%pc)
    move.l  (%sp)+, 0x1C(%a0)           /* csParam = pointer to picture, mask, text */
    bra.s   ctl_ok
ctl_drvinfo:
    move.l  #0x00000401, 0x1C(%a0)      /* Internal fixed SCSI drive */
ctl_ok:
    moveq   #0, %d0
ctl_done:
    btst    #9, 0x06(%a0)               /* noQueueBit? */
    bne.s   ctl_imm
    move.l  0x08FC.w, -(%sp)            /* Tail-jump JIODone without clobbering A2 */
    rts
ctl_imm:
    move.w  %d0, 0x10(%a0)
    rts
ctl_killio:
    moveq   #0, %d0
    rts

    /* =========================================================================
     * 6. Driver Status (A0 = CntrlParam*, A1 = DCE*)
     * ========================================================================= */
drvr_status:
    move.w  0x1A(%a0), %d1              /* csCode */
    cmpi.w  #8, %d1                     /* DriveStatus (22 bytes) */
    beq.s   stat_drvsts
    moveq   #-18, %d0                   /* statusErr */
    bra.s   ctl_done
stat_drvsts:
    movem.l %a2-%a3, -(%sp)
    lea     0x1C(%a0), %a2              /* dst = csParam */
    clr.w   (%a2)+                      /* track = 0 */
    movea.l g_drvq_ptr(%pc), %a3        /* src = DrvQEl - 4 (20 bytes) */
    moveq   #4, %d0                     /* 5 longs = 20 bytes */
stat_cp:
    move.l  (%a3)+, (%a2)+
    dbra    %d0, stat_cp
    movem.l (%sp)+, %a2-%a3
    moveq   #0, %d0
    bra.s   ctl_done

    /* =========================================================================
     * 7. Driver PC-Relative Persistent Variables (lives in writable System Heap!)
     * ========================================================================= */
    .align 2
g_part_start: .long 0
g_part_count: .long 0
g_scsi_id:    .word 0
g_pad:        .word 0
g_drvq_ptr:   .long 0

    /* A hard disk, 32 x 32 points, drawn for this project; then its mask, and the text "Where" in the Finder's Get Info */
g_icon:
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x0FFFFFF0                  /* ....########################.... */
    .long   0x10000008                  /* ...#........................#... */
    .long   0x20000004                  /* ..#..........................#.. */
    .long   0x40000002                  /* .#............................#. */
    .long   0xFFFFFFFF                  /* ################################ */
    .long   0x80000001                  /* #..............................# */
    .long   0x80000001                  /* #..............................# */
    .long   0x9FFFFE01                  /* #..####################........# */
    .long   0x90000201                  /* #..#..................#........# */
    .long   0x9FFFFE31                  /* #..####################...##...# */
    .long   0x80000031                  /* #.........................##...# */
    .long   0x80000001                  /* #..............................# */
    .long   0x80000001                  /* #..............................# */
    .long   0xFFFFFFFF                  /* ################################ */
    .long   0x3C00003C                  /* ..####....................####.. */
    .long   0x3C00003C                  /* ..####....................####.. */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000                  /* ................................ */
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x0FFFFFF0
    .long   0x1FFFFFF8
    .long   0x3FFFFFFC
    .long   0x7FFFFFFE
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0xFFFFFFFF
    .long   0x3C00003C
    .long   0x3C00003C
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .long   0x00000000
    .byte   12
    .ascii  "JES-68K SCSI"
    .align  2
