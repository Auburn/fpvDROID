# fpvDROID study: stream8822b.S (wifi-sdr, with fpvDROID's changes) as a guest of the vendor firmware: loaded at
# 0x80028000 while that runs, called from ar_txtest's idle loop. Differences: state at DMEM 0x8020A100 and bank
# records at 0x8020A200 (the vendor's own data is at 0x80201000); returns after +0x3C banks (0: never); and lets held frames
# go at set times: DMEM 0x8020A010 the chip time wanted (0: none), 0x8020A014 when it was done, 0x8020A018 the period
# (0: once), 0x8020A024 its fraction in 1/256 us, 0x8020A028 the fraction carried.
# While it runs the host writes no memory of the chip's; it speaks through two registers of the MAC's second port,
# which is not used. REG 0x700 (from here): when the ADC began. REG 0x708 (from the host), taken up at each bank's start
# when it has changed: top byte 255, the rest the number of banks to stop after; any other top byte (a serial number),
# bits 16..23 a signed step of the next release in us, bits 0..15 the period's new fraction (1/256 us).
# SPDX-License-Identifier: GPL-2.0-only
# Bank-scheduled LA streamer for the 8822B embedded CPU (MIPS16, little-endian), linked at 0x80000230.
#
# The LA ring (TXFF 0x20000..0x40000, 8 B/sample) is two 64 KiB banks. The CPU arms the ring, then
# for each bank, once the chip clock says the ADC has finished it (and is filling the other bank),
# ships it as four C2H data packets plus one trailer, all out bulk-IN EP 0x84 in order:
#
#   bank bytes [0, 128)        saved to the trailer before descriptor 0 overwrites [104, 128)
#   chunk k (k = 0..3)         payload [128 + k*16352, +16352), its 24-byte RX descriptor written
#                              in place just before it (over the already-shipped tail of chunk k-1)
#   trailer                    RX SRAM 0x1000: descriptor (host-staged) + 128 B prefix + stamps
#   sentinel                   after shipping, the bank's last sample is overwritten with
#                              0xA5A5A5A5_5E47F1E1; the ADC must have replaced it by the next
#                              revolution, otherwise the host knows the bank tail was shipped early
#
# Timing is open-loop on REG 0x568 (us) in fifths of a microsecond, so bank periods are exact
# integers at every rate: period5 = 512 << rate. measured: the ring starts at TXFF 0x20000 within
# ~1 us of the arm write and the ADC clock does not drift against REG 0x568 (latime, 5 s).
# The host halts the CPU to stop; the only host register traffic while streaming is a gain change
# (stream88xx.cpp, live gain: one EP0 transfer per bank).
#
# Gapped mode (+0x24 = 1; for rates the link cannot carry continuously, e.g. on USB 2): every round
# arms the LA (the writer restarts at bank 0), waits one bank time + guard, stops the LA, and ships
# bank 0 while the writer is stopped. Banks are then complete but not contiguous.
#
# DMEM block at 0x80201000 (host-seeded fields marked *):
#   +0x00 magic 0x57535431 ("WST1")  +0x04 seq (banks shipped)   +0x08 state (1 = running)
#   +0x0C target5 (current bank)     +0x10 t_arm (us)           *+0x14 arm LA (0 = synthetic)
#  *+0x18 period5                   *+0x1C guard5               *+0x20 data descriptor word 0
#  *+0x24 gapped (1) / continuous (0)  *+0x28 us a request may stay pending before an RX DMA pulse (0: never)
#   +0x2C when the request in hand was written (us)             *+0x30 RX DMA pulses given (seeded 0)
#  *+0x34 a bank that would start more than this after due is skipped (fifths; 0: never)  *+0x38 banks skipped
#  *+0x100, +0x140 bank 0 / 1 records: +0 bank CPU base, +4 + 8k {descriptor CPU addr, request}
# Trailer payload (RX SRAM, CPU 0xb8701018): 128 B prefix, then seq, target5, start5, end5, pulses, when each
# of the four data packets was taken (5 x REG 0x568), banks skipped.
        .set    noreorder
        .set    mips16

        .macro  LI32 reg, val
        lui     \reg, (((\val) + 0x8000) >> 16) & 0xffff
        addiu   \reg, ((\val) & 0xffff) - (((\val) & 0x8000) << 1)
        .endm

        # v0 = 5 * REG 0x568 (clobbers v1)
        .macro  NOW5
        lw      $3, 0x568($17)
        sll     $2, $3, 2
        addu    $2, $2, $3
        .endm

        # let held transmit frames go at a set time, and hold the rest again 600 us later (clobbers v0, v1; s0 = state,
        # s1 = MAC). From 0x8020A010: time wanted (0: none), when it was done, period to the next (0: once), when to
        # hold again (0: not).
        .macro  RELEASE
        lw      $2, -0xf0($16)
        beqz    $2, 96f
        lw      $3, 0x568($17)
        subu    $3, $3, $2
        lw      $2, -0xb4($16)          # fpvDROID: us early (0x8020A04C; 0 unless the host says)
        addu    $3, $3, $2
        slti    $3, 0
        btnez   96f
        # fpvDROID: a narrow reply on another channel, when the host has armed it (0x8020A030 RF18 write word there,
        # +4 the word back, +8 0x8ac narrow, +12 0x8ac as it was, +16 the mark, +20 us until the queue is held again)
        lw      $3, -0xc0($16)
        LI32    $2, 0x4e425446
        xor     $3, $2
        bnez    $3, 81f
        lw      $2, -0xd0($16)
        sw      $2, 0xc90($17)
        sw      $2, 0xe90($17)
        li      $3, 100
80:     addiu   $3, -1
        bnez    $3, 80b                 # ~25 us: the radio settles
        lw      $2, -0xc8($16)
        sw      $2, 0x8ac($17)
81:     lw      $2, -0xf0($16)
        li      $3, 0
        sb      $3, 0x522($17)          # transmit pause off
        lw      $3, 0x568($17)
        sw      $3, -0xec($16)
        lw      $2, -0xc0($16)          # armed: when to go back (0x8020A048)
        sw      $2, -0xb8($16)          # (the mark itself first: cleared below when not armed)
        LI32    $3, 0x4e425446
        xor     $2, $3
        bnez    $2, 83f
        lw      $2, -0xbc($16)
        lw      $3, -0xec($16)
        addu    $2, $2, $3
        b       84f
83:     li      $2, 0
84:     sw      $2, -0xb8($16)
        lw      $3, -0xec($16)
        addiu   $3, 600
        sw      $3, -0xe4($16)
        lw      $2, -0xf0($16)
        lw      $3, -0xe8($16)
        beqz    $3, 95f
        addu    $2, $2, $3
        sw      $2, -0xf0($16)
        lw      $2, -0xd8($16)          # the period's fraction (1/256 us), carried
        lw      $3, -0xdc($16)
        addu    $2, $2, $3
        srl     $3, $2, 8
        sll     $2, $2, 24
        srl     $2, $2, 24
        sw      $2, -0xd8($16)
        lw      $2, -0xf0($16)
        addu    $2, $2, $3
        sw      $2, -0xf0($16)
        b       96f
        nop
95:     sw      $3, -0xf0($16)          # (v1 is 0 here: no next time)
96:     lw      $2, -0xe4($16)
        beqz    $2, 94f
        lw      $3, 0x568($17)
        subu    $3, $3, $2
        slti    $3, 0
        btnez   94f
        li      $3, 0xff
        sb      $3, 0x522($17)          # hold what is still queued
        li      $3, 0
        sw      $3, -0xe4($16)
94:     lw      $2, -0xb8($16)          # fpvDROID: back to the channel and width it was, once the reply is out
        beqz    $2, 82f
        lw      $3, 0x568($17)
        subu    $3, $3, $2
        slti    $3, 0
        btnez   82f
        lw      $2, -0xc4($16)
        sw      $2, 0x8ac($17)
        lw      $2, -0xcc($16)
        sw      $2, 0xc90($17)
        sw      $2, 0xe90($17)
        li      $2, 0
        sw      $2, -0xb8($16)
        lw      $2, -0xac($16)          # fpvDROID: the capture started again after it (0x8020A054: the host asks)
        sw      $2, -0xb0($16)
82:
        .endm

        # Write the C2H request in v0 and wait for the engine to take the packet (clobbers v0, v1).
        #
        # fpvDROID: on some USB 3 hosts the engine now and then never takes a request (the C2H wedge, FINDINGS §4:
        # 0x294 BIT16 stays set). Switching the RX DMA enables in REG_CR (0x100 bits 1 and 3) off and on lets it
        # go again (measured from the host on a wedged chip: fpvDROID's wedge lab). So a request still pending
        # +0x28 us after it was written gets that pulse, counted at +0x30, and the wait starts over. A limit of
        # 0 waits for ever, as before. The engine takes a 16 KiB packet in 38..49 us.
        # Write the C2H request in v0 (clobbers v1).
        .macro  REQUEST
        sw      $2, 0x294($17)
        lw      $3, 0x568($17)
        sw      $3, 0x2c($16)           # when the request was written (us)
        .endm

        # Wait for the engine to take the requested packet (clobbers v0, v1).
        # Tight spin loop matching stream8822b.S: RELEASE runs once per packet right after REQUEST
        # (in parallel with the ~40 us C2H DMA) instead of hammering uncached MAC 0x568 inside this loop.
        .macro  TAKEN
99:     lw      $2, 0x294($17)
        lui     $3, 1
        and     $2, $3
        beqz    $2, 97f                 # taken: done
        lw      $3, 0x28($16)
        beqz    $3, 99b                 # no limit
        lw      $2, 0x568($17)
        lw      $3, 0x2c($16)
        subu    $2, $2, $3              # us waited so far
        lw      $3, 0x28($16)
        sltu    $2, $3
        btnez   99b                     # within the limit
        lbu     $2, 0x100($17)
        li      $3, 0xf5
        and     $3, $2
        sb      $3, 0x100($17)          # HCI_RXDMA_EN and RXDMA_EN off
        li      $3, 40
98:     addiu   $3, -1
        bnez    $3, 98b                 # ~10 us
        sb      $2, 0x100($17)          # and on again
        lw      $2, 0x30($16)
        addiu   $2, 1
        sw      $2, 0x30($16)           # pulses given
        lw      $3, 0x568($17)
        sw      $3, 0x2c($16)
        b       99b
97:
        .endm

        .macro  SEND
        REQUEST
        RELEASE
        TAKEN
        .endm

        .text
        .globl  _start
_start:
        LI32    $16, 0x8020a100         # s0 = DMEM state block
        di      $2                      # mask vendor firmware interrupts while streaming (restored on return)
        sw      $2, 0x44($16)
        lui     $17, 0xb864             # s1 = MAC registers (uncached)
        LI32    $7, 0x8020a200          # a3 = bank 0 record
        LI32    $2, 0x57535431
        sw      $2, 0($16)
        li      $2, 0
        sw      $2, 4($16)              # seq = 0
        sw      $2, 0x40($16)           # nothing from the host acted on
        sw      $2, -0xc0($16)          # no retune armed
        sw      $2, -0xb8($16)
        sw      $2, -0xb4($16)
        sw      $2, -0xb0($16)
        sw      $2, -0xac($16)
        li      $2, 600
        sw      $2, -0xbc($16)
        li      $2, 0
        sw      $2, 0x708($17)
        li      $2, 1
        sw      $2, 8($16)              # running
        lw      $2, 0x14($16)
        beqz    $2, 1f                  # synthetic: banks are host-filled, leave the LA stopped
        li      $3, 0xcb
        sb      $3, 0x7c0($17)          # arm: the ADC starts bank 0 now
1:      lw      $3, 0x568($17)
        sw      $3, 0x10($16)           # t_arm
        sw      $3, 0x700($17)          # and told to the host
        sll     $2, $3, 2
        addu    $2, $2, $3
        lw      $4, 0x18($16)
        addu    $2, $2, $4
        lw      $4, 0x1c($16)
        addu    $2, $2, $4
        sw      $2, 0x0c($16)           # target5 = 5 t_arm + period5 + guard5

bank:   lw      $2, -0xb0($16)          # fpvDROID: the width was switched: the capture's writer no longer keeps our time
        beqz    $2, 8f
        li      $2, 0
        sw      $2, -0xb0($16)
        sb      $2, 0x7c0($17)          # stop, and arm again on a boundary of the old schedule, so that a bank's
9:      lw      $5, 0x0c($16)           # number still says when it was taken (the next one; the writer starts in the first half whatever its number)
        lw      $4, 0x18($16)
        subu    $5, $5, $4
        lw      $4, 0x1c($16)
        subu    $5, $5, $4              # when bank seq starts (fifths)
        NOW5
        subu    $2, $2, $5
        slti    $2, 0
        bteqz   7f                      # it has begun
70:     NOW5
        subu    $2, $2, $5
        slti    $2, 0
        btnez   70b
        li      $3, 0xcb
        sb      $3, 0x7c0($17)          # the writer starts bank 0 now
        LI32    $7, 0x8020a200
        b       8f
7:      lw      $2, 0x0c($16)
        lw      $4, 0x18($16)
        addu    $2, $2, $4
        sw      $2, 0x0c($16)
        lw      $2, 4($16)
        addiu   $2, 1
        sw      $2, 4($16)
        lw      $2, 0x38($16)
        addiu   $2, 1
        sw      $2, 0x38($16)           # told to the host as skipped: it keeps in step, and keeps the next bank
        b       9b
8:      lw      $2, 0x708($17)          # a word from the host?
        lw      $3, 0x40($16)
        xor     $3, $2
        beqz    $3, 91f
        sw      $2, 0x40($16)
        srl     $4, $2, 24
        cmpi    $4, 254                 # fpvDROID: narrow replies on (bit 0) or off, worked out here: the host
        bteqz   85f                     # writes no memory while frames are queued (its copy engine jams)
        cmpi    $4, 255
        btnez   90f
        sll     $2, $2, 8
        srl     $2, $2, 8
        sw      $2, 0x3c($16)           # stop after so many banks
        b       91f
85:     li      $3, 1
        and     $3, $2
        beqz    $3, 87f
        lw      $3, -0xc0($16)
        bnez    $3, 91f                 # armed already
        lw      $4, 0x8ac($17)
        li      $3, 0xc0
        and     $3, $4
        bnez    $3, 91f                 # narrow just now (a reply going out): the host asks again
        sw      $4, -0xc4($16)          # 0x8ac to go back to
        li      $3, 4                   # bit 2: 5 MHz rather than 10
        and     $3, $2
        beqz    $3, 77f
        li      $3, 0x40
        b       78f
77:     li      $3, 0x80
78:
        or      $3, $4
        sw      $3, -0xc8($16)          # 0x8ac narrow
        lw      $3, 0x2860($17)         # RF 0x18 as it is (path A)
        sll     $3, $3, 12
        srl     $3, $3, 12
        LI32    $4, 0x01800000
        or      $3, $4
        sw      $3, -0xcc($16)          # the write word that goes back
        li      $4, 2                   # bit 1: the channel below (a 10 MHz link)
        and     $4, $2
        beqz    $4, 79f
        addiu   $3, -2
79:
        addiu   $3, 1
        sw      $3, -0xd0($16)          # the narrow channel
        LI32    $3, 1900
        sw      $3, -0xbc($16)          # us until back
        li      $3, 100
        sw      $3, -0xb4($16)          # us early
        li      $3, 1
        sw      $3, -0xac($16)          # start the capture again after
        LI32    $3, 0x4e425446
        sw      $3, -0xc0($16)          # armed (last)
        b       91f
87:     li      $3, 0
        sw      $3, -0xc0($16)
        sw      $3, -0xb4($16)
        sw      $3, -0xac($16)
        b       91f
90:     lw      $3, -0xf0($16)          # the next release (0: none planned)
        beqz    $3, 91f
        sll     $4, $2, 8
        sra     $4, $4, 24
        addu    $3, $3, $4
        sw      $3, -0xf0($16)
        sll     $2, $2, 16
        srl     $2, $2, 16
        sw      $2, -0xdc($16)
91:     lw      $3, 0x3c($16)
        beqz    $3, 93f
        lw      $2, 4($16)
        sltu    $2, $3
        btnez   93f
        lw      $2, 0x44($16)
        li      $3, 1
        and     $2, $3
        beqz    $2, 92f
        ei
92:     jr      $31                     # all the banks asked for: back to the idle loop
        nop
93:     lw      $3, 0x24($16)
        beqz    $3, 5f
        li      $3, 0xcb
        sb      $3, 0x7c0($17)          # gapped: arm, the writer restarts at bank 0
        NOW5
        lw      $4, 0x18($16)
        addu    $2, $2, $4
        lw      $4, 0x1c($16)
        addu    $2, $2, $4
        sw      $2, 0x0c($16)           # target5 = now5 + period5 + guard5
5:      lw      $5, 0x0c($16)           # a1 = target5
        # fpvDROID: a bank that would start this late could not go out whole before the ADC comes back to it (the
        # host sets the limit from that): not shipped. The seq moves on, the count of skipped banks goes in the
        # trailer, and the next bank goes on time. Without this, after the host stopped reading for a few ms the
        # program shipped every bank late until it caught up (at 40 MS/s ~34 us a bank on a Pixel 8 Pro), and the
        # host, dropping them, ended the run.
        lw      $3, 0x34($16)
        beqz    $3, 2f
        NOW5
        subu    $2, $2, $5              # how late it would start (fifths, signed)
        lw      $3, 0x34($16)
        slt     $3, $2                  # T = limit < late
        bteqz   2f
        lw      $2, 0x18($16)
        addu    $5, $5, $2
        sw      $5, 0x0c($16)           # target5 += period5
        lw      $2, 4($16)
        addiu   $2, 1
        sw      $2, 4($16)              # seq++
        lw      $2, 0x38($16)
        addiu   $2, 1
        sw      $2, 0x38($16)           # banks skipped
        li      $2, 0x40
        xor     $7, $2                  # other bank record (continuous only: gapped seeds +0x34 = 0)
        b       5b
2:      RELEASE
        lw      $2, -0xb0($16)
        bnez    $2, bank                # (start the capture again first)
        lw      $5, 0x0c($16)
        NOW5
        subu    $2, $2, $5
        slti    $2, 0                   # T = now5 < target5
        btnez   2b
        addu    $4, $2, $5              # a0 = start5
        lw      $3, 0x24($16)
        beqz    $3, 6f
        li      $3, 0
        sb      $3, 0x7c0($17)          # gapped: stop the LA (bank 0 stays as captured)
6:
        LI32    $6, 0xb8701098          # a2 = trailer stamps
        lw      $2, 4($16)
        sw      $2, 0($6)               # seq
        sw      $5, 4($6)               # target5
        sw      $4, 8($6)               # start5

        lw      $4, 0($7)               # a0 = bank CPU base
        # Save prefix to fast DMEM (unrolled) so packet 0 starts immediately; copy DMEM -> RX SRAM while packet 0 ships.
        LI32    $6, 0x8020a300
        .set    off, 0
        .rept   32
        lw      $2, off($4)
        sw      $2, off($6)
        .set    off, off + 4
        .endr

        move    $4, $7
        addiu   $4, 4                   # a0 = &record.chunk[0]
        li      $5, 4
4:      lw      $6, 0($4)               # a2 = descriptor CPU address
        lw      $2, 0x20($16)
        sw      $2, 0($6)               # length | OWN
        li      $2, 0
        sw      $2, 4($6)
        sw      $5, 12($6)              # packets left (4..1): enables keep_short hole recovery in BankAssembler
        sw      $2, 16($6)
        sw      $2, 20($6)
        lui     $2, 0x1000
        sw      $2, 8($6)               # byte 11 = 0x10: C2H
        lw      $2, 4($4)
        REQUEST
        cmpi    $5, 4
        btnez   71f
        LI32    $6, 0x8020a300          # packet 0 is in flight: copy prefix to RX SRAM trailer meanwhile
        LI32    $3, 0xb8701018
        li      $5, 32
72:     lw      $2, 0($6)
        sw      $2, 0($3)
        addiu   $6, 4
        addiu   $3, 4
        addiu   $5, -1
        bnez    $5, 72b
        li      $5, 4
71:     RELEASE                         # runs once per packet in parallel with C2H DMA
        TAKEN
        NOW5                            # fpvDROID: when this packet was taken, for the host's deadline
        sll     $6, $5, 2               # a2 = 4 * packets left, 4..1
        LI32    $3, 0xb87010bc          # trailer stamps + 36
        subu    $3, $3, $6              # + 20 for packet 0 ... + 32 for packet 3
        sw      $2, 0($3)
        addiu   $4, 8
        addiu   $5, -1
        bnez    $5, 4b

        NOW5
        LI32    $6, 0xb8701098
        sw      $2, 12($6)              # end5
        lw      $2, 0x30($16)
        sw      $2, 16($6)              # RX DMA pulses given so far (see SEND)
        lw      $2, 0x38($16)
        sw      $2, 36($6)              # banks skipped so far
        lw      $6, 0($7)
        LI32    $2, 0xfff8
        addu    $6, $6, $2              # a2 = last sample of the bank
        LI32    $2, 0x5e47f1e1
        sw      $2, 0($6)
        LI32    $2, 0xa5a5a5a5
        sw      $2, 4($6)
        LI32    $2, 0x00011000          # trailer: RX SRAM 0x1000
        SEND

        lw      $2, 4($16)
        addiu   $2, 1
        sw      $2, 4($16)              # seq++
        lw      $2, 0x0c($16)
        lw      $3, 0x18($16)
        addu    $2, $2, $3
        sw      $2, 0x0c($16)           # target5 += period5
        lw      $2, 0x24($16)
        bnez    $2, bank                # gapped: always bank 0
        li      $2, 0x40
        xor     $7, $2                  # other bank record
        b       bank
        nop
