; Counts falling edges of SRQ on the serial bus, which reach the FLAG input of
; CIA 1, and notes when each came.
;
;   cl65 -t c64 -C c64-asm.cfg -u __EXEHDR__ -o srqcount.prg srqcount.s
;
;   $C000  how many
;   $C001  1 when it is ready to count
;   $C100  for each: timer B of CIA 1, low byte first. It counts cycles down.
;
; It never ends. The screen is off, so that the VIC does not stop the processor.

count    = $C000
ready    = $C001
times    = $C100
cia1     = $DC00

        .code
        sei
        lda #0
        sta count
        sta $D011
        lda #$7F
        sta cia1 + 13                   ; no interrupts from CIA 1
        lda cia1 + 13
        lda #$FF
        sta cia1 + 6
        sta cia1 + 7
        lda #$11
        sta cia1 + 15                   ; timer B: from $FFFF, again and again
        lda #<edge
        sta $0314
        lda #>edge
        sta $0315
        lda #$90
        sta cia1 + 13                   ; an interrupt from FLAG only
        cli
        lda #1
        sta ready
wait:   jmp wait

edge:   lda cia1 + 6
        ldx cia1 + 7                    ; read 4 cycles after the low byte:
        cmp #4
        bcs same                        ; too late if that went below 0
        inx
same:   pha
        lda count
        asl a
        tay
        pla
        sta times,y
        txa
        sta times + 1,y
        inc count
        lda cia1 + 13                   ; ready for the next one
        pla                             ; as the Kernal's interrupt ends
        tay
        pla
        tax
        pla
        rti
