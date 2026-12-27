# In place of the vendor firmware's idle loop: calls whatever the host has loaded. DMEM 0x8020A000: +0 marker,
# +32 the address to call (host writes it, odd for MIPS16; cleared before the call). The program returns with jr ra.
        .set noreorder
        .set mips16
        .globl _start
_start: lui     $2, 0x8021
        addiu   $2, -0x6000             # 0x8020A000
        li      $3, 0
        sw      $3, 32($2)
        lui     $4, 0x5a5a
        addiu   $4, 0x1234
        sw      $4, 0($2)
1:      lui     $2, 0x8021
        addiu   $2, -0x6000
        lw      $3, 32($2)
        beqz    $3, 1b
        li      $4, 0
        sw      $4, 32($2)
        jalr    $3
        nop
        b       1b
        nop
