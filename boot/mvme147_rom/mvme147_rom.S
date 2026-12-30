| JES-68K: what OpenBSD/mvme68k expects to find in the MVME147's ROM, written by ourselves. 4 KB at 0xFF800000, followed
| by the first contents of the 2 KB of NVRAM at 0xFFFE0000. Both lie in SDRAM behind OpenBSD's 32 MB.
|
| Motorola's program hands over to the kernel with its arguments on the stack and offers a few services through
| TRAP #15. This does the same, for the kernel that the boot menu has loaded.
| tools/build_mvme147_rom.py assembles it, tools/jes16_sd_builder.py fills in `entry`, `howto` and the date.

	.equ	SCC,   0xFFFE3002		| console: control, data
	.equ	CLOCK, 0xFFFE07F8		| control, then seconds to year
	.equ	NVRAM, 0xFFFE0000
	.equ	STARTED, NVRAM+0x700		| 0 until this program has run once

	.text
rom:	.long	0x00008000, start
	.rept	45
	.long	surprise			| vectors 2 to 46
	.endr
	.long	service				| 47: TRAP #15
	.org	0x100
entry:	.long	0				| the kernel's first instruction
howto:	.long	0				| 0 = start normally, 2 = single user

start:	move.w	#0x2700,%sr
	lea	rom(%pc),%a0
	movec	%a0,%vbr
	move.l	#0x0808,%d0			| both caches: empty and off
	movec	%d0,%cacr
	moveq	#0,%d0
	movec	%d0,%sfc
	movec	%d0,%dfc
	lea	STARTED,%a0
	tst.b	(%a0)
	bne.s	again
	addq.b	#1,(%a0)
	lea	hello(%pc),%a0
	bsr	print

	lea	NVRAM+0x7F0,%a0			| the clock has no battery: it starts at the date on the card
	lea	CLOCK,%a1
	move.b	#0x80,(%a1)+
	moveq	#6,%d0
1:	move.b	(%a0)+,(%a1)+
	dbra	%d0,1b
	clr.b	CLOCK

	lea	args_end(%pc),%a0		| the arguments, at the stack pointer 0x8000
	lea	0x801C,%a1
	moveq	#6,%d0
2:	move.l	-(%a0),-(%a1)
	dbra	%d0,2b
	move.l	howto(%pc),0x8004
	move.l	%a1,%sp
	move.l	entry(%pc),-(%sp)
	lea	zeros(%pc),%a0
	movem.l	(%a0),%d0-%d7/%a0-%a6
	rts

again:	lea	bye(%pc),%a0			| the kernel in memory has been used: only the boot menu can load it again
	bra.s	stop
surprise:
	lea	oops(%pc),%a0
stop:	move.w	#0x2700,%sr
	bsr	print
3:	stop	#0x2700
	bra.s	3b

print:	move.b	(%a0)+,%d0			| text at a0, up to a zero
	beq.s	5f
	bsr	putc
	bra.s	print
putc:	btst	#2,SCC				| d0
	beq.s	putc
	move.b	%d0,SCC+1
5:	rts

	.org	0x220
return:	trap	#15				| the kernel's return address
	.short	0x63
	bra.s	return

| TRAP #15 with the number of the service behind it, its arguments and results on the stack
service:
	movem.l	%d0-%d1/%a0-%a2,-(%sp)		| 20 bytes, then SR, PC, format, arguments
	move.l	22(%sp),%a0
	move.w	(%a0)+,%d1
	move.l	%a0,22(%sp)
	cmpi.w	#0x70,%d1			| the board's identity
	bne.s	1f
	move.l	#0xFF800400,28(%sp)
	bra.s	9f
1:	cmpi.w	#0x20,%d1			| a character
	bne.s	2f
	move.b	28(%sp),%d0
	bsr	putc
	bra.s	9f
2:	cmpi.w	#0x21,%d1			| a text from ... to
	beq.s	3f
	cmpi.w	#0x22,%d1			| ... and a new line
	bne.s	6f
3:	movem.l	28(%sp),%a0-%a1
4:	cmpa.l	%a1,%a0
	bcc.s	5f
	move.b	(%a0)+,%d0
	bsr	putc
	bra.s	4b
5:	cmpi.w	#0x22,%d1
	bne.s	9f
	lea	crlf(%pc),%a0
	bsr	print
	bra.s	9f
6:	cmpi.w	#0x63,%d1			| the end
	bne.s	9f
	lea	bye(%pc),%a0
	bra	stop
9:	movem.l	(%sp)+,%d0-%d1/%a0-%a2
	rte

	.balign	4
args:	.long	0xFF800220, 0, 0xFFFE4000, 0, 0, 0, 0	| return, howto, SCSI chip, controller, unit, partition, symbols
args_end:
zeros:	.skip	60

hello:	.asciz	"\r\nJES-68K: OpenBSD/mvme68k on an MVME147's chipset (MC68030, MC68882, 32 MB)\r\n\r\n"
bye:	.asciz	"\r\nStopped. Ctrl+Alt+Home brings the boot menu back.\r\n"
oops:	.asciz	"\r\nException without a handler.\r\nStopped. Ctrl+Alt+Home brings the boot menu back.\r\n"
crlf:	.asciz	"\r\n"

	.org	0x400				| struct mvmeprom_brdid of the kernel
	.ascii	"BDID"
	.byte	0x01, 0x05, 0x01, 0x94		| revision, month, day, year
	.short	96, 0, 0x0147			| size, -, model
	.ascii	"A "
	.short	0
	.byte	0x00, 0x30			| family, 68030
	.skip	8
	.long	0x02430000			| revision of the ROM
	.org	0x1000

	.org	0x1774				| NVRAM: size of the memory, last three bytes of the network address 08:00:3E
	.long	0x02000000
	.byte	0x4A, 0x14, 0x70, 0
	.org	0x17F0				| seconds, minutes, hours, day of the week, day, month, year (BCD)
date:	.byte	0x00, 0x00, 0x00, 0x05, 0x01, 0x01, 0x26
	.org	0x1800
