; Looks for the devices 4 to 30 on the serial bus.
;
;   cl65 -t c64 -C c64-asm.cfg -u __EXEHDR__ -o finddev.prg finddev.s
;
;   $C3FF      1 when everything is done
;   $C400 + n  1 if there is a device n
;
; LISTEN alone finds nothing out if there is any other device: all of them
; answer ATN. Only the one that was called takes the byte after it, so this
; sends one. It is a RETURN to the command channel, which no device minds.

FIRST    = 4
LAST     = 30
done     = $C3FF
found    = $C400
status   = $90
SECOND   = $FF93
CIOUT    = $FFA8
UNLSN    = $FFAE
LISTEN   = $FFB1
READST   = $FFB7

        .code
        ldx #0
        txa
clear:  sta found,x
        inx
        cpx #LAST + 1
        bne clear
        sta done
        lda #FIRST
        sta number

next:   lda #0
        sta status
        lda number
        jsr LISTEN
        lda #$6F
        jsr SECOND
        lda #13
        jsr CIOUT                       ; the Kernal keeps it until UNLSN
        jsr UNLSN
        jsr READST
        ldx number
        cmp #0
        bne none
        lda #1
        sta found,x
none:   inx
        stx number
        cpx #LAST + 1
        bne next
        lda #1
        sta done
        rts

number: .byte 0
