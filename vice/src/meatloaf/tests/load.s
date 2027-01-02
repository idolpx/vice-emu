; Loads FILE from each device in turn with the Kernal, then moves the bus lines
; by hand. test_off.py records every access to $DD00 while it runs.
;
;   cl65 -t c64 -C c64-asm.cfg -u __EXEHDR__ --asm-define FIRST=8 \
;        [--asm-define SECOND=9] -o load.prg load.s
;
; FIRST goes to $2000, SECOND to $4000. Afterwards:
;   $C000  1 when everything is done
;   $C001  for each device: carry, A and the Kernal's status after LOAD
;   $C010  for each pattern written to $DD00: three values read back

done     = $C000
results  = $C001
levels   = $C010
status   = $90
cia2     = $DD00
SETLFS   = $FFBA
SETNAM   = $FFBD
LOAD     = $FFD5

        .code
        lda #0
        sta done

.macro  get device, address, slot
        lda #1
        ldx #device
        ldy #0                          ; to the address in X and Y
        jsr SETLFS
        lda #4
        ldx #<name
        ldy #>name
        jsr SETNAM
        lda #0
        ldx #<address
        ldy #>address
        jsr LOAD
        sta results + slot * 3 + 1
        lda #0
        rol a
        sta results + slot * 3
        lda status
        sta results + slot * 3 + 2
.endmacro

        get FIRST, $2000, 0
.ifdef SECOND
        get SECOND, $4000, 1
.endif

; Every combination of ATN, CLK and DATA, read back at once, then after the
; drives had time to answer. Interrupts off, screen off: even timing.
        sei
        lda $D011
        pha
        and #$EF
        sta $D011
        ldx #0
        ldy #0
next:   lda patterns,x
        sta cia2
        lda cia2
        sta levels,y
        iny
        lda cia2
        sta levels,y
        iny
        jsr wait
        lda cia2
        sta levels,y
        iny
        inx
        cpx #patterns_end - patterns
        bne next
        pla
        sta $D011
        cli

        lda #1
        sta done
        rts

wait:   lda #0                          ; about 2.5 ms
@loop:  sec
        sbc #1
        nop
        nop
        bne @loop
        rts

name:   .byte "file"                    ; unshifted letters on the C64

; Bit 3 = ATN, 4 = CLK, 5 = DATA, 1 pulls the line. Bits 0-2 stay as they are
; after a reset. The last pattern lets go of everything.
patterns:
        .byte $07, $17, $27, $37, $0F, $1F, $2F, $3F, $0F, $07, $17, $07
patterns_end:
