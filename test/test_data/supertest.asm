;
; supertest.asm - targeted tests for pnes JIT edge cases.
;
; Every check deadlocks on failure (Bcc * / jmp *), so the trap address tells
; which check failed (see supertest.lst). On success it deadlocks at $F000.
;
; Assemble (from test/test_data):
;   as65_142\as65.exe -l -lsupertest.lst -m -n -z -osupertest.bin supertest.asm
;
; All code must stay at $C000 or above: test.c runs this image after the
; functional test in the same process, and the JIT cache is keyed by address.
;

trap    macro
        jmp *           ;failed anyway
        endm
trap_eq macro
        beq *           ;failed equal (zero)
        endm
trap_ne macro
        bne *           ;failed not equal (non zero)
        endm
trap_cs macro
        bcs *           ;failed carry set
        endm
trap_cc macro
        bcc *           ;failed carry clear
        endm
trap_mi macro
        bmi *           ;failed minus (bit 7 set)
        endm
trap_pl macro
        bpl *           ;failed plus (bit 7 clear)
        endm
trap_vs macro
        bvs *           ;failed overflow set
        endm
trap_vc macro
        bvc *           ;failed overflow clear
        endm

; Make the binary start at $0000 so it is a full 64K image (RAM is zero-filled).
        org $0000
        db  0

        org $C000
start
        cld
        ldx #$ff
        txs

; ---- 1. abs,X / abs,Y crossing the $0800 RAM mirror boundary ----
; $07F0+$20 = $0810, which mirrors $0010.

        lda #$5a
        sta $10
        ldx #$20
        lda #0
        lda $07f0,x
        cmp #$5a
        trap_ne
        ldy #$20
        lda #0
        lda $07f0,y
        cmp #$5a
        trap_ne

        lda #$a5
        sta $07f0,x
        lda $10
        cmp #$a5
        trap_ne
        lda #$3c
        sta $07f0,y
        lda $10
        cmp #$3c
        trap_ne

; read-modify-write through the wrapped address
        inc $07f0,x
        lda $10
        cmp #$3d
        trap_ne
        asl $07f0,x
        lda $10
        cmp #$7a
        trap_ne

; base near the boundary, index that does not cross: $07F0+$05 = $07F5
        lda #$77
        sta $07f5
        ldx #$05
        lda #0
        lda $07f0,x
        cmp #$77
        trap_ne

; mirrored base that crosses: $0FF0+$20 = $1010, mirrors $0010
        ldx #$20
        lda #$c3
        sta $0ff0,x
        lda $10
        cmp #$c3
        trap_ne

; mirrored base that does not cross: $0A00+$05 = $0A05, mirrors $0205
        ldx #$05
        lda #$99
        sta $0a00,x
        lda $0205
        cmp #$99
        trap_ne
        ldy #$05
        lda #$98
        sta $1a00,y
        lda $0205
        cmp #$98
        trap_ne

; ---- 2. flags around the wrapped address calculation ----
; The wrap uses an x64 AND, which clobbers host flags.

        ldx #$20
        lda #$05
        sta $10
        sec
        lda #$10
        adc $07f0,x     ; $10 + $05 + C(1)
        cmp #$16
        trap_ne
        clc
        lda #$10
        adc $07f0,x     ; $10 + $05 + C(0)
        cmp #$15
        trap_ne

; flags set before a wrapped store must still be correct after it
        lda #0          ; Z=1
        sta $07f0,x
        trap_ne
        lda #$80        ; N=1 Z=0
        sta $07f0,x
        trap_pl
        trap_eq
        sec
        sta $07f0,x
        trap_cc
        clc
        sta $07f0,x
        trap_cs

; ---- 3. flags across push / pop ----
; The x64 inc/dec of the stack pointer keeps CF but changes ZF/SF.

        lda #$05
        cmp #$05        ; Z=1 C=1 N=0
        pha
        trap_ne
        trap_cc
        trap_mi
        pla
        lda #$05
        cmp #$06        ; Z=0 C=0 N=1
        pha
        trap_eq
        trap_cs
        trap_pl
        pla

; JSR pushes the return address twice
        lda #$05
        cmp #$05
        jsr check_z_set
        lda #$05
        cmp #$06
        jsr check_z_clear

; ---- 4. IO through the PPU OAM registers ($2003 addr, $2004 data) ----

        lda #$05
        sta $2003
        lda #$ab
        sta $2004       ; OAM[5] = $AB
        lda #$05
        sta $2003
        lda #0
        lda $2004       ; reads do not increment the OAM address
        cmp #$ab
        trap_ne

; indexed IO
        ldx #$03
        lda #$07
        sta $2000,x     ; $2003 = 7
        ldx #$04
        lda #$cd
        sta $2000,x     ; OAM[7] = $CD
        lda #$07
        sta $2003
        lda #0
        lda $2000,x     ; $2004
        cmp #$cd
        trap_ne

; flags from an IO read
        lda #$07
        sta $2003
        lda #0          ; Z=1 N=0
        lda $2004       ; $CD: Z=0 N=1
        trap_eq
        trap_pl

; ---- 5. indirect addressing into RAM mirrors ----

        lda #$f0
        sta $20
        lda #$07
        sta $21         ; ($20) = $07F0
        ldy #$20
        lda #$e1
        sta ($20),y     ; $07F0+$20 = $0810, mirrors $0010
        lda $10
        cmp #$e1
        trap_ne
        lda #$5f
        sta $10
        lda #0
        lda ($20),y
        cmp #$5f
        trap_ne

        lda #$05
        sta $22
        lda #$0a
        sta $23         ; ($22) = $0A05, mirrors $0205
        ldx #$02
        lda #$4b
        sta ($20,x)     ; pointer at $22
        lda $0205
        cmp #$4b
        trap_ne
        lda #$4c
        sta $0205
        lda #0
        lda ($20,x)
        cmp #$4c
        trap_ne

; ---- 6. abs,X / abs,Y crossing 2K page boundaries outside RAM ----

; ROM table straddling $D800 (contiguous)
        ldx #$0c
        lda #0
        lda rom_table,x ; $D7F8+$0C = $D804
        cmp #$c4
        trap_ne
        ldy #$02
        lda #0
        lda rom_table,y ; $D7FA, no cross
        cmp #$b2
        trap_ne

; ex_ram straddling $6800 (contiguous)
        ldx #$0c
        lda #$e7
        sta $67f8,x     ; $6804
        lda #0
        lda $6804
        cmp #$e7
        trap_ne
        lda #0
        lda $67f8,x
        cmp #$e7
        trap_ne

; ex_ram into ROM: $7FF8+$0C = $8004 (not contiguous)
        ldx #$0c
        lda #0
        lda $7ff8,x
        cmp #$94
        trap_ne
        ldx #$02
        lda #$6a
        sta $7ffa       ; same base, no cross
        lda #0
        lda $7ff8,x
        cmp #$6a
        trap_ne

; wrap past $FFFF: $FFF8+$10 = $0008
        lda #$3e
        sta $08
        ldx #$10
        lda #0
        lda $fff8,x
        cmp #$3e
        trap_ne

; ---- 7. host flags kept across instructions that do not change them ----

; carry across INX/DEX/INY/DEY and INC/DEC memory (x64 inc/dec keep CF)
        sec
        ldx #$05
        dex
        trap_cc
        inx
        trap_cc
        ldy #$05
        dey
        trap_cc
        iny
        trap_cc
        clc
        dex
        trap_cs
        inc $10
        trap_cs
        sec
        dec $10
        trap_cc

; Z/N from INX/DEX themselves
        ldx #$01
        dex
        trap_ne
        dex
        trap_pl
        trap_eq

; V must survive INX (x64 inc clobbers OF)
        clc
        lda #$7f
        adc #$01        ; V=1
        inx
        trap_vc
        clv
        inx
        trap_vs

; memory stores keep N/Z, register transfers recompute them
        lda #0
        sta $10
        trap_ne
        lda #$80
        sta $10
        trap_pl
        lda #0          ; Z=1
        ldx #$05
        txa             ; Z=0 N=0
        trap_eq
        trap_mi
        lda #$90
        tax             ; N=1
        trap_pl
        ldy #0
        tya             ; Z=1
        trap_ne

; CLC/SEC whose result is overwritten
        clc
        sec
        lda #$01
        adc #$01        ; 1+1+C(1)
        cmp #$03
        trap_ne
        sec
        clc
        trap_cs
        lda #$01
        adc #$01        ; 1+1+C(0)
        cmp #$02
        trap_ne

; flags after an in-block loop (cycle op after the loop keeps host flags)
        sec
        ldx #$04
st_loop
        dex
        bne st_loop
        trap_ne
        trap_cc
        trap_mi

; ---- 8. JSR/RTS ----

; leaf subroutine: the RTS ends up in the same block as the (inlined) JSR
        ldx #0
        jsr leaf_inx
        jsr leaf_inx
        jsr leaf_inx
        cpx #3
        trap_ne

; same call site run repeatedly: later iterations use the patched direct RTS jump
        ldx #0
        ldy #5
call_loop
        jsr leaf_inx
        dey
        bne call_loop
        cpx #5
        trap_ne

; callee that changes its return address: the expected-return check must fail over
        ldx #0
        jsr leaf_redirect
        trap            ; must not return here
redirect_target
        cpx #$42
        trap_ne
        tsx
        cpx #$ff        ; stack balanced again
        trap_ne

; ---- 9. flags inside loops within one block ----

; BIT feeding a backward branch: N=1, V=1, Z=1 (A & $C0 = 0), so neither branch is taken.
        lda #$c0
        sta $11
        lda #$00
bit_wait_n
        bit $11
        bpl bit_wait_n
        trap_vc         ; V read after the loop, so BIT must compute all three flags
bit_wait_z
        bit $11
        bne bit_wait_z
        trap_vc

; C written before a backward branch, overwritten after the loop, and read at the loop head.
        lda #0
        sta $12
        ldx #3
        sec
carry_loop
        lda $12
        adc #0          ; $12 += C: 1 on the first pass, 0 after the CLC below
        sta $12
        clc
        dex
        bne carry_loop
        sec             ; kills C after the loop (linear liveness would drop the CLC)
        lda $12
        cmp #1
        trap_ne

; ---- 10. store loops (JIT op_memset fast path) ----
; Every loop is checked at its boundaries, plus the final index and flags.

; stride 4 from Y=0 (SMB sprite clear): every 4th byte, 64 iterations
        lda #$11
        sta $0301       ; between strided bytes, must survive
        sta $03fd
        lda #$f8
        ldy #$00
        sec             ; C and V are not touched by the loop
        clv
sl_s4
        sta $0300,y
        iny
        iny
        iny
        iny
        bne sl_s4
        trap_ne         ; Z=1
        trap_mi         ; N=0
        trap_cc
        trap_vs
        cpy #0
        trap_ne
        lda $0300
        cmp #$f8
        trap_ne
        lda $03fc
        cmp #$f8
        trap_ne
        lda $0301
        cmp #$11
        trap_ne
        lda $03fd
        cmp #$11
        trap_ne

; stride 4 from Y=4 (SMB's other entry): $0300 untouched
        lda #$22
        sta $0300
        lda #$e8
        ldy #$04
sl_s4b
        sta $0300,y
        iny
        iny
        iny
        iny
        bne sl_s4b
        lda $0300
        cmp #$22
        trap_ne
        lda $0304
        cmp #$e8
        trap_ne
        lda $03fc
        cmp #$e8
        trap_ne

; stride -1, DEX/BNE from $10: writes base+$10 .. base+1, never base+0
        lda #$33
        sta $0400
        sta $0411
        lda #$aa
        ldx #$10
sl_dex
        sta $0400,x
        dex
        bne sl_dex
        cpx #0
        trap_ne
        lda $0400
        cmp #$33
        trap_ne
        lda $0401
        cmp #$aa
        trap_ne
        lda $0410
        cmp #$aa
        trap_ne
        lda $0411
        cmp #$33
        trap_ne

; DEX/BNE from X=0: 256 iterations, the whole page
        lda #$bb
        ldx #$00
sl_full
        sta $0500,x
        dex
        bne sl_full
        lda $0500
        cmp #$bb
        trap_ne
        lda $0501
        cmp #$bb
        trap_ne
        lda $05ff
        cmp #$bb
        trap_ne

; INY, CPY #imm, BNE: exits with Y=$20, Z=1, C=1
        lda #$44
        sta $0620
        lda #$cc
        ldy #$00
sl_cpy
        sta $0600,y
        iny
        cpy #$20
        bne sl_cpy
        trap_ne
        trap_cc
        cpy #$20
        trap_ne
        lda $061f
        cmp #$cc
        trap_ne
        lda $0620
        cmp #$44
        trap_ne

; INY, CPY #imm, BCC: from $08 up to $0F
        lda #$55
        sta $0647
        sta $0650
        lda #$c1
        ldy #$08
sl_bcc
        sta $0640,y
        iny
        cpy #$10
        bcc sl_bcc
        trap_cc         ; C=1 at exit
        cpy #$10
        trap_ne
        lda $0647
        cmp #$55
        trap_ne
        lda $0648
        cmp #$c1
        trap_ne
        lda $064f
        cmp #$c1
        trap_ne
        lda $0650
        cmp #$55
        trap_ne

; DEX, CPX #imm, BCS: from $1F down to $10, exits with X=$0F, C=0
        lda #$66
        sta $066f
        lda #$c2
        ldx #$1f
sl_bcs
        sta $0660,x
        dex
        cpx #$10
        bcs sl_bcs
        trap_cs
        cpx #$0f
        trap_ne
        lda $066f
        cmp #$66
        trap_ne
        lda $0670
        cmp #$c2
        trap_ne
        lda $067f
        cmp #$c2
        trap_ne

; DEX/BPL from 7: writes 7..0, exits with X=$FF, N=1
        lda #$c3
        ldx #$07
sl_bpl
        sta $0680,x
        dex
        bpl sl_bpl
        trap_pl
        cpx #$ff
        trap_ne
        lda $0680
        cmp #$c3
        trap_ne
        lda $0687
        cmp #$c3
        trap_ne

; DEX/BPL starting at $90 (already negative): exactly one store
        lda #$77
        sta $070f
        lda #$c4
        ldx #$90
sl_bpl1
        sta $0680,x
        dex
        bpl sl_bpl1
        cpx #$8f
        trap_ne
        lda $0710
        cmp #$c4
        trap_ne
        lda $070f
        cmp #$77
        trap_ne

; zp,X
        lda #$88
        sta $e0
        lda #$5a
        ldx #$08
sl_zpx
        sta $e0,x
        dex
        bne sl_zpx
        lda $e0
        cmp #$88
        trap_ne
        lda $e1
        cmp #$5a
        trap_ne
        lda $e8
        cmp #$5a
        trap_ne

; zp,X wrapping from $FF to $00: X=$22..$01 writes $E1..$FF and $00..$02
        lda #$5b
        ldx #$22
sl_zpw
        sta $e0,x
        dex
        bne sl_zpw
        lda $ff
        cmp #$5b
        trap_ne
        lda $00
        cmp #$5b
        trap_ne
        lda $02
        cmp #$5b
        trap_ne

; STX zp,Y (value in X, index Y)
        ldx #$79
        ldy #$03
sl_zpy
        stx $40,y
        dey
        bne sl_zpy
        lda $41
        cmp #$79
        trap_ne
        lda $43
        cmp #$79
        trap_ne

; two stores in one loop
        lda #$c5
        ldy #$04
sl_two
        sta $0320,y
        sta $0330,y
        dey
        bne sl_two
        lda $0324
        cmp #$c5
        trap_ne
        lda $0331
        cmp #$c5
        trap_ne

; (zp),Y into RAM: fast path, full page from Y=0
        lda #$99
        sta $047f
        lda #$80
        sta $24
        lda #$04
        sta $25         ; ($24) = $0480
        lda #$dd
        ldy #$00
sl_ind
        sta ($24),y
        iny
        bne sl_ind
        lda $0480
        cmp #$dd
        trap_ne
        lda $057f
        cmp #$dd
        trap_ne
        lda $047f
        cmp #$99
        trap_ne

; (zp),Y pointing into zero page: guard fails, normal loop
        lda #$c0
        sta $24
        lda #$00
        sta $25         ; ($24) = $00C0
        lda #$aa
        sta $c0
        lda #$de
        ldy #$10
sl_indz
        sta ($24),y
        dey
        bne sl_indz
        lda $c0
        cmp #$aa
        trap_ne
        lda $c1
        cmp #$de
        trap_ne
        lda $d0
        cmp #$de
        trap_ne

; (zp),Y whose window runs past $07FF: guard fails, normal loop
        lda #$50
        sta $24
        lda #$07
        sta $25         ; ($24) = $0750
        lda #$df
        ldy #$08
sl_indh
        sta ($24),y
        dey
        bne sl_indh
        lda $0751
        cmp #$df
        trap_ne
        lda $0758
        cmp #$df
        trap_ne

; window crossing the $0800 mirror: not a fast path, must still mirror
        lda #$e1
        ldx #$20
sl_mir
        sta $07f0,x
        dex
        bne sl_mir
        lda $07f1
        cmp #$e1
        trap_ne
        lda $0005       ; $0805 mirrors $0005
        cmp #$e1
        trap_ne
        lda $0010       ; $0810
        cmp #$e1
        trap_ne

; loop head at the start of a block (reached through JMP (ind))
        lda #(sl_head&$ff)
        sta $30
        lda #(sl_head>>8)
        sta $31
        lda #$e2
        ldy #$06
        jmp ($0030)
sl_head
        sta $0390,y
        dey
        bne sl_head
        jmp sl_head_done
sl_head_done
        lda $0396
        cmp #$e2
        trap_ne
        lda $0391
        cmp #$e2
        trap_ne
        cpy #0
        trap_ne

; ---- 11. flags crossing block boundaries (successor liveness) ----
; php / plp first forces the old (wrong) value into the flag bytes in memory. Then a flag is
; set in one block and read by the next. The other successor overwrites that flag, so only
; a correct analysis of the reading successor keeps the store. Branch conditions come from
; RAM ($50 = 1, $51 = 0) so the JIT cannot fold them and every branch is a real block exit.

        lda #$01
        sta $50
        lda #$00
        sta $51

; C, taken branch: the target reads C first
        clc
        php
        plp
        sec
        lda $50
        bne fb_c_taken  ; taken, ends the block
        clc             ; fall-through overwrites C
        trap
fb_c_taken
        trap_cc

; C, fall-through: the next instruction reads C, the taken target overwrites it
        clc
        php
        plp
        sec
        lda $51
        bne fb_c_other  ; not taken
        trap_cc
        jmp fb_c_ft_done
fb_c_other
        clc
        trap
fb_c_ft_done

; C read only after the successor's own branch (unresolved there, must stay live)
        clc
        php
        plp
        sec
        lda $50
        bne fb_c_late
        clc
        trap
fb_c_late
        ldy $51         ; writes N/Z, not C
        beq fb_c_late2  ; taken, ends this block too
        trap
fb_c_late2
        trap_cc

; Z set by a load before a branch on N, read by the target
        ldx #$01        ; Z=0
        php
        plp
        lda $51         ; Z=1 N=0
        bpl fb_z_taken  ; taken
        ldx #$01        ; fall-through overwrites Z
        trap
fb_z_taken
        trap_ne

; V across a block boundary
        clv
        php
        plp
        clc
        lda #$7f
        adc #$01        ; V=1
        ldx $50
        bne fb_v_taken
        clv
        trap
fb_v_taken
        trap_vc

; successor overwrites C before reading it (the store may go, result must hold)
        sec
        lda $50
        bne fb_dead
        trap
fb_dead
        clc
        trap_cs

; C across an RTS (unknown successor: everything stays live)
        clc
        php
        plp
        jsr fb_set_c
        trap_cc

; ---- 12. forward branches inside a block (merge points) ----
; A forward branch whose target the decoder reaches stays in the block. The checks branch
; forward to a trap placed after them, so the trap ends the block and the merge is in-block.
; $50 = 1, $51 = 0 (section 11).

; taken path arrives with other flags than the fall-through would leave
        lda $50
        bne fw_z1       ; taken, Z=0
        lda #0
fw_z1   beq fw_z1_bad
        lda $51
        beq fw_z1_ok
fw_z1_bad
        trap
fw_z1_ok

; fall-through path arrives at the merge
        lda $51
        bne fw_z2       ; not taken
        lda #1          ; Z=0
fw_z2   beq fw_z2_bad
        lda $51
        beq fw_z2_ok
fw_z2_bad
        trap
fw_z2_ok

; constants are not known at a merge (folding CPX #0; BNE with X=1 would be wrong)
        ldx #0
        ldy $50
        bne fw_k        ; taken, X stays 0
        ldx #1
fw_k    cpx #0
        bne fw_k_bad
        lda $51
        beq fw_k_ok
fw_k_bad
        trap
fw_k_ok

; C set before the branch, read after the merge (flags in memory there): the SEC must be stored
        clc
        php
        plp
        sec
        lda $50
        bne fw_c        ; taken
        clc
fw_c    bcc fw_c_bad
        lda $51
        beq fw_c_ok
fw_c_bad
        trap
fw_c_ok

; same through the fall-through
        clc
        php
        plp
        sec
        lda $51
        bne fw_c2       ; not taken
        ldx #0
fw_c2   bcc fw_c2_bad
        lda $51
        beq fw_c2_ok
fw_c2_bad
        trap
fw_c2_ok

; forward branch into a loop body
        ldy #0
        ldx #4
        lda $50
        bne fw_in       ; taken
fw_loop iny
fw_in   dex
        bne fw_loop
        cpy #3
        bne fw_in_bad
        lda $51
        beq fw_in_ok
fw_in_bad
        trap
fw_in_ok

; merge inside a loop body (odd X skips the INY)
        ldx #4
        ldy #0
fw_m    txa
        and #1
        bne fw_m_odd
        iny
fw_m_odd
        dex
        bne fw_m
        cpy #2
        bne fw_m_bad
        lda $51
        beq fw_m_ok
fw_m_bad
        trap
fw_m_ok

; ---- 13. accesses through a pointer: RAM / ROM fast paths, slow path, IO ----

; RAM
        lda #$a5
        sta $0305
        lda #$00
        sta $34
        lda #$03
        sta $35
        ldy #$05
        lda ($34),y
        cmp #$a5
        trap_ne

; RAM mirror ($0B05 = $0305, slow path), read and write
        lda #$0b
        sta $35
        lda ($34),y
        cmp #$a5
        trap_ne
        lda #$5c
        sta ($34),y
        lda $0305
        cmp #$5c
        trap_ne

; ROM, crossing the $D800 page
        lda #(rom_table&$ff)
        sta $34
        lda #(rom_table>>8)
        sta $35
        ldy #$0a
        lda ($34),y     ; $D802
        cmp #$c2
        trap_ne

; from below ROM into it: $7FFC + 4 = $8000
        lda #$fc
        sta $34
        lda #$7f
        sta $35
        ldy #$04
        lda ($34),y
        cmp #$90
        trap_ne

; wraps at $FFFF: $FFF0 + $20 = $0010
        lda #$3c
        sta $10
        lda #$f0
        sta $34
        lda #$ff
        sta $35
        ldy #$20
        lda ($34),y
        cmp #$3c
        trap_ne

; pointer at $FF: the high byte comes from $00
        lda #$05
        sta $ff
        lda #$03
        sta $00
        ldy #$00
        lda ($ff),y     ; $0305
        cmp #$5c
        trap_ne

; (zp,X) into RAM
        lda #$77
        sta $0300
        lda #$00
        sta $34
        lda #$03
        sta $35
        ldx #$02
        lda ($32,x)
        cmp #$77
        trap_ne

; IO: controller strobe and reads through a pointer to $4016 (the agreement test compares RAM)
        lda #$16
        sta $34
        lda #$40
        sta $35
        ldy #$00
        lda #$01
        sta ($34),y
        lda #$00
        sta ($34),y
        lda ($34),y
        sta $0360
        lda ($34),y
        sta $0361

; ---- 14. collapsed JSR/RTS (inlined callee returns inside the block) ----

; same callee twice in one block, with a loop inside: each copy loops on its own
        ldy #0
        ldx #3
        jsr cl_count
        ldx #2
        jsr cl_count
        cpy #5
        trap_ne

; nested collapsed calls
        ldx #0
        jsr cl_outer
        cpx #2
        trap_ne

; collapsed call inside a loop
        ldx #4
        ldy #0
cl_l    jsr cl_iny
        dex
        bne cl_l
        cpy #4
        trap_ne

; flags set in the callee, read after the return
        clc
        jsr cl_setc
        trap_cc
        ldx #1
        jsr cl_setz
        trap_ne

; the callee leaves the block from inside (branch to code the decoder never reached),
; its real RTS then returns through the stack
        jsr cl_exit
        cmp #7
        trap_ne

; callee rewrites its return address (page 1 store): must not collapse
        jsr cl_patch
        trap
cl_patched
        tsx
        cpx #$ff
        trap_ne

; ---- 15. JSR / RTS where the return address wraps around the stack page ----
; JSR stores the return address with one 16-bit store and RTS loads it with one 16-bit
; load, except when the two bytes wrap ($0100 / $01FF): then byte accesses.
; $FF and $0200 hold a marker, a wrong 16-bit access would hit them.
        lda #$5a
        sta $ff
        sta $0200

; JSR at SP=$00: hi to $0100, lo to $01FF
        ldx #$00
        txs
        jsr sw_check0
sw_ret0
        tsx
        cpx #$00
        trap_ne

; JSR at SP=$01: hi to $0101, lo to $0100 (no wrap), the callee's RTS runs at SP=$FF
        ldx #$01
        txs
        jsr sw_check1
sw_ret1
        tsx
        cpx #$01
        trap_ne

; real RTS (address pushed by hand) at SP=$FE: reads $01FF, $0100
        ldx #$00
        txs
        lda #((sw_rts0-1)>>8)
        pha
        lda #((sw_rts0-1)&$ff)
        pha
        rts
        trap
sw_rts0
        tsx
        cpx #$00
        trap_ne

; real RTS at SP=$FF: reads $0100, $0101
        ldx #$01
        txs
        lda #((sw_rts1-1)>>8)
        pha
        lda #((sw_rts1-1)&$ff)
        pha
        rts
        trap
sw_rts1
        tsx
        cpx #$01
        trap_ne

        lda $ff
        cmp #$5a
        trap_ne
        lda $0200
        cmp #$5a
        trap_ne
        ldx #$ff
        txs

        jmp success

sw_check0
        lda $0100
        cmp #((sw_ret0-1)>>8)
        trap_ne
        lda $01ff
        cmp #((sw_ret0-1)&$ff)
        trap_ne
        lda $ff
        cmp #$5a
        trap_ne
        rts

sw_check1
        lda $0101
        cmp #((sw_ret1-1)>>8)
        trap_ne
        lda $0100
        cmp #((sw_ret1-1)&$ff)
        trap_ne
        rts

cl_count
        iny
        dex
        bne cl_count
        rts

cl_outer
        jsr cl_inx
        jsr cl_inx
        rts

cl_inx
        inx
        rts

cl_iny
        iny
        rts

cl_setc
        sec
        rts

cl_setz
        lda $51         ; Z=1
        rts

cl_exit
        lda $50
        bne cl_exit_far ; taken
        lda #0
        rts
cl_exit_far
        lda #7
        rts

cl_patch
        tsx
        lda #((cl_patched-1)&$ff)
        sta $0101,x
        lda #((cl_patched-1)>>8)
        sta $0102,x
        rts

fb_set_c
        sec
        rts

leaf_inx
        inx
        rts

leaf_redirect
        pla
        pla
        lda #((redirect_target-1)>>8)
        pha
        lda #((redirect_target-1)&$ff)
        pha
        ldx #$42
        rts

check_z_set
        trap_ne
        rts

check_z_clear
        trap_eq
        rts

; data only, never executed: no JIT cache entries
        org $8000
        db  $90,$91,$92,$93,$94,$95,$96,$97

        org $D7F8
rom_table
        db  $b0,$b1,$b2,$b3,$b4,$b5,$b6,$b7     ; $D7F8-$D7FF
        db  $c0,$c1,$c2,$c3,$c4,$c5,$c6,$c7     ; $D800-$D807

        org $F000
success
        jmp *           ;test passed, no errors

        org $FFFA
        dw  success     ;NMI
        dw  start       ;RESET
        dw  success     ;IRQ
