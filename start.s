.module start

.globl _main
.globl _port_in, _port_out, _write_buffer, _read_buffer, _video_set, _writable, _video_hires
.globl _intro_unpack, _intro_packed
.globl _midi_pick_track, _midi_merge_tick, _midi_track_buffers
.globl _midi_byte, _midi_refill_byte, _midi_next_event, _midi_next_event_slow
.globl _stop_requested

.area _CODE

; RAND USR entry. ZX81 SLOW video reserves IX and AF'. The C compiler uses
; IY for stack addressing, so install a display continuation that leaves IY
; alone. Switch back at the start of an upper border before returning to BASIC.
start:
    ; Check the interface before using its high RAM or changing SP.
    ld bc,#0xe007
    ld a,#0xaa
    out (c),a
    ex (sp),hl
    ex (sp),hl
    in a,(c)
    cp #0xf0
    jr nz,boot_return
    ld hl,#0
    add hl,sp
    ld a,h
    cp #0x80
    jr c,boot_start
    cp #0x9d
    jr c,boot_return
boot_start:
    push iy
    ; BASIC normally keeps its stack below 8000h or near A000h/C000h.
    ; Use the reserved high work stack while the player is running.
    ld (basic_sp),sp
    ld sp,#0x9c00
    call next_frame
    ; Bit 6 of the keyboard port is the video standard strap. The saved
    ; .P contains the PAL default, so recover the live machine setting.
    in a,(0xfe)
    rlca
    rlca
    sbc a,a
    and #24
    add a,#31
    ld (0x4028),a
    ld (video_margin),a
    ld h,a
    ld l,#25
    ld (video_request),hl
    ld a,l
    ld (video_rows),a
    ld hl,#0x4035
    set 7,(hl)           ; free-running ROM frame counter
    ld ix,#draw_rows
    call _main
    ld sp,(basic_sp)
    pop iy
    call next_frame
    ld ix,#0x0281
boot_return:
    ld bc,#0
    ret

next_frame:
    ld hl,#0x4034
    ld a,(hl)
frame_loop:
    cp (hl)
    jr z,frame_loop
    ret

; Stack argument convention keeps the full 16-bit I/O address.
_port_in:
    ld hl,#2
    add hl,sp
    ld c,(hl)
    inc hl
    ld b,(hl)
    in l,(c)
    ret

_port_out:
    ld hl,#2
    add hl,sp
    ld c,(hl)
    inc hl
    ld b,(hl)
    inc hl
    ld a,(hl)
    out (c),a
    ret

; Transfer up to 255 bytes without a C function call for each byte.
_write_buffer:
    ld hl,#2
    add hl,sp
    ld e,(hl)
    inc hl
    ld d,(hl)
    inc hl
    ld a,(hl)
    ex de,hl
    ld d,a
    ld bc,#0x4007
write_loop:
    ld a,(hl)
    out (c),a
    inc hl
    dec d
    jr nz,write_loop
    ret

_read_buffer:
    ld hl,#2
    add hl,sp
    ld e,(hl)
    inc hl
    ld d,(hl)
    inc hl
    ld b,(hl)
    ex de,hl
    ld c,#7
    inir
    ret

; Test and restore a RAM byte. Read the actual bus after the write;
; an optimizer must not forward the stored value into the probe result.
_writable:
    ld c,(hl)
    ld a,c
    cpl
    ld b,a
    ld (hl),a
    ld a,(hl)
    ld (hl),c
    cp b
    ld a,#0
    ret nz
    inc a
    ret

_video_set:
    ; L = number of ROM display lines (includes leading HALT), H = margin.
    ld (video_request),hl
    ld hl,#apply_video
    ld (end_of_frame+1),hl
    jp next_frame

; NMI continuation for a 24-line text display. Entry follows the ROM NMI's
; register pushes. The ROM scanline routine runs the D_FILE as video opcodes.
draw_rows:
    ; Keep the ROM's first-scanline instruction timing. Only patch the
    ; high byte of LD BC,nn when selecting the full or compact screen.
    ld a,r
    .db 0x01,0x01  ; LD BC,nn opcode and C operand
video_rows:
    .db 25          ; B operand (number of rows)
    ld a,#0xf5
    call 0x02b5
    dec hl
    call border
end_of_frame:
    ; The ROM continues with a JP here. Patch its target for one frame
    ; only when switching layouts, so steady-state video follows ROM timing.
    jp frame_body
apply_video:
    ld hl,(video_request)
    ld a,l
    ld (video_rows),a
    ld a,h
    ld (video_margin),a
    ld hl,#frame_body
    ld (end_of_frame+1),hl
    jp frame_body
frame_body:
    ; Match the ROM's free-running 15-bit frame-counter sequence.
    ld hl,(0x4034)
    dec hl
    ld a,#0x7f
    and h
    or l
    ld a,h
    jr nz,frame_nonzero
    rla
    jr store_frame
frame_nonzero:
    ld b,(hl)
    scf
store_frame:
    ld h,a
    ld (0x4034),hl
    ret nc

    ; The ROM keyboard scan asserts VSYNC. Keep its scan and debounce timing
    ; so the video cadence is the same when keys are held.
    call 0x02bb
    ld bc,(0x4025)
    ld (0x4025),hl
    ld a,b
    add a,#2
    sbc hl,bc
    ld a,(0x4027)
    or h
    or l
    ld e,b
    ld b,#11
    ld hl,#0x403b
    res 0,(hl)
    jr nz,debounce
    bit 7,(hl)
    set 0,(hl)
    ret z
    dec b
    nop
    scf
debounce:
    ld hl,#0x4027
    ccf
    rl b
debounce_delay:
    djnz debounce_delay
    ld b,(hl)
    ld a,e
    cp #0xfe
    sbc a,a
    or (hl)
    and #0x1f
    rra
    ld (hl),a
    out (0xff),a
    ld hl,(0x400c)
    set 7,h
    call border
display_entry:
    jr draw_rows

; Switch only the one-byte JR displacement at a frame boundary. Keeping
; the same branch in text mode preserves the transport display timing.
_video_hires:
    ld a,h
    or l
    ld a,#(draw_rows-display_entry-2)
    jr z,select_display
    ld (bitmap_base),hl
    ld a,#(wrx_rows-display_entry-2)
select_display:
    ld (display_entry+1),a
    jp next_frame

; WRX raster. A mirrored instruction stream supplies 32 display bytes
; from the I/R refresh address, and each scanline takes 207 T-states.
; NOTICE: wrx_rows and wrx_pixels closely follow HRG_handler and
; HRG_LineStart in z88dk's zx81_hrg.asm (WRX technique by Wilf Rigter,
; HRG_Tool by Matthias Swatosch, handler changes by Stefano Bodrato).
; https://github.com/z88dk/z88dk/blob/master/lib/target/zx81/classic/zx81_hrg.asm
; They are not covered by this project's MIT license. z88dk's terms are in
; Z88DK-LICENSE.txt. Changed for MIDIPLAY in December 2026: adjusted left
; delay for the mode-dispatch JR, 192 lines only, a relocatable bitmap base
; and the player's own border and frame handling.
wrx_rows:
    ; Account for the 12 T-state mode-dispatch JR before this entry.
    ld b,#5
wrx_left:
    djnz wrx_left
    ld hl,#0
    nop
    dec b
    ld hl,(bitmap_base)
    ld de,#32
    ld b,#192
wrx_row:
    ld a,h
    ld i,a
    ld a,l
    call wrx_pixels+0x8000
    add hl,de
    dec b
    jp nz,wrx_row
    ld a,#0x1e
    ld i,a
    call border
    jp frame_body

wrx_pixels:
    ld r,a
    .rept 32
    nop
    .endm
    ret nz

bitmap_base:
    .dw 0

; The ROM keyboard scan refreshes MARGIN, so keep our private border
; length in sync with the selected display height.
border:
    pop ix
    ; Keep the ROM's border setup timing, using absolute RAM addresses
    ; because IY is live in the player. LD BC,(nn) is 20 T-states versus
    ; the original 19; the absolute flag test is 21 versus 20.
    ld bc,(video_margin)
    ld a,(0x403b)
    bit 7,a
    jr z,fast_border
    ld a,c
    neg
    inc a
    ex af,af'
    out (0xfe),a
    ; Original display epilogue, without a jump after enabling NMI.
    pop hl
    pop de
    pop bc
    pop af
    ret
fast_border:
    jp 0x02a9

basic_sp:
    .dw 0
video_request:
    .dw 0
video_margin:
    .db 55

; SDCC call(1): track pointer in HL, signed 16-bit return in DE.
; Only the boundary case needs the C refill routine.
_midi_byte:
    ld de,#17
    add hl,de
    ld a,(hl)
    inc hl
    cp (hl)
    jr z,byte_refill
    ld c,(hl)
    inc (hl)
    ld de,#6
    add hl,de
    ld e,(hl)
    inc hl
    ld d,(hl)
    ld l,c
    ld h,#0
    add hl,de
    ld e,(hl)
    ld d,#0
    ret
byte_refill:
    ld de,#-18
    add hl,de
    jp _midi_refill_byte

; Poll the S and SPACE keyboard rows directly. Return a C bool in A.
_stop_requested:
    ld bc,#0xfdfe
    in a,(c)
    bit 1,a
    jr z,stop_pressed
    ld b,#0x7f
    in a,(c)
    and #1
    xor #1
    ret
stop_pressed:
    ld a,#1
    ret

; Most channel events have a one-byte delta and are wholly cached.
; Decode them directly, falling back without modifying the track if the
; event crosses a cache boundary, uses a long delta, is meta/SysEx, is
; invalid, or would overflow the accumulated tick.
_midi_next_event:
    push iy
    push hl
    pop iy
    ld a,17 (iy)
    sub 18 (iy)
    cp #4
    jp c,event_slow
    ld l,24 (iy)
    ld h,25 (iy)
    ld e,18 (iy)
    ld d,#0
    add hl,de
    ld c,(hl)
    bit 7,c
    jp nz,event_slow
    inc hl
    ld b,(hl)
    bit 7,b
    jr z,event_running
    ld a,b
    cp #0xf0
    jp nc,event_slow
    inc hl
    ld d,(hl)
    bit 7,d
    jp nz,event_slow
    ld a,#3
    jr event_kind
event_running:
    ld d,b
    ld b,19 (iy)
    ld a,b
    cp #0x80
    jp c,event_slow
    cp #0xf0
    jp nc,event_slow
    ld a,#2
event_kind:
    push af
    ld a,b
    and #0xe0
    cp #0xc0
    jr z,event_two
    inc hl
    ld e,(hl)
    bit 7,e
    jr nz,event_bad_data
    pop af
    inc a
    ld l,#3
    jr event_commit
event_two:
    pop af
    ld l,#2
event_commit:
    ld h,a
    ; Preflight the only possible 32-bit overflow before changing the tick.
    ld a,1 (iy)
    add a,c
    jr nc,event_tick
    ld a,2 (iy)
    and 3 (iy)
    and 4 (iy)
    inc a
    jp z,event_slow
    ld a,1 (iy)
    add a,c
event_tick:
    ld 1 (iy),a
    jr nc,event_store
    inc 2 (iy)
    jr nz,event_store
    inc 3 (iy)
    jr nz,event_store
    inc 4 (iy)
event_store:
    ld a,18 (iy)
    add a,h
    ld 18 (iy),a
    ld 19 (iy),b
    ld 20 (iy),b
    ld 21 (iy),d
    ld 22 (iy),e
    ld 23 (iy),l
    xor a
    ld 13 (iy),a
    ld 14 (iy),a
    ld 15 (iy),a
    ld 16 (iy),a
    inc a
    pop iy
    ret
event_bad_data:
    pop af
event_slow:
    push iy
    pop hl
    pop iy
    jp _midi_next_event_slow

; Share the track arena: place each read buffer after active descriptors.
; Stack arguments are first, limit, buffer length; cache pointer is at +24.
_midi_track_buffers:
    push iy
    ld iy,#4
    add iy,sp
    ld l,0 (iy)
    ld h,1 (iy)
    ld e,2 (iy)
    ld d,3 (iy)
track_buffer_loop:
    ld bc,#24
    add hl,bc
    ld (hl),e
    inc hl
    ld (hl),d
    inc hl
    ld a,e
    add a,4 (iy)
    ld e,a
    jr nc,track_buffer_next
    inc d
track_buffer_next:
    ld a,h
    cp 3 (iy)
    jr nz,track_buffer_loop
    ld a,l
    cp 2 (iy)
    jr nz,track_buffer_loop
    pop iy
    ret

; Track layout in midi.c: ended at offset 0, tick at offset 1,
; 26 bytes per track. Return the earliest tick, preserving track order.
; Consecutive events at an identical tick usually require only a short scan
; from the last selected track, rather than a full minimum selection.
_midi_pick_track:
    push iy
    ld iy,#4
    add iy,sp
    ld l,4 (iy)
    ld h,5 (iy)
    ld a,h
    or l
    jr z,pick_minimum
    ld de,#_midi_merge_tick
pick_same:
    ld a,h
    cp 3 (iy)
    jr nz,pick_same_active
    ld a,l
    cp 2 (iy)
    jr z,pick_minimum
pick_same_active:
    ld a,(hl)
    cp #2
    jr z,pick_same_next
    push hl
    push de
    inc hl
    ld b,#4
pick_same_compare:
    ld a,(de)
    cp (hl)
    jr nz,pick_same_miss
    inc de
    inc hl
    djnz pick_same_compare
    pop de
    pop hl
    pop iy
    ret
pick_same_miss:
    pop de
    pop hl
pick_same_next:
    ld bc,#26
    add hl,bc
    jr pick_same

pick_minimum:
    ld l,0 (iy)
    ld h,1 (iy)
    ld de,#0
pick_candidate:
    ld a,(hl)
    cp #2
    jr z,pick_next
    ld a,d
    or e
    jr z,pick_replace
    push hl
    push de
    ld bc,#4
    add hl,bc
    ex de,hl
    add hl,bc
    ex de,hl
    ld b,#4
pick_compare:
    ld a,(de)
    cp (hl)
    jr nz,pick_difference
    dec de
    dec hl
    djnz pick_compare
    pop de
    pop hl
    jr pick_next
pick_difference:
    pop de
    pop hl
    jr c,pick_next
pick_replace:
    ld d,h
    ld e,l
pick_next:
    ld bc,#26
    add hl,bc
    ld a,h
    cp 3 (iy)
    jr nz,pick_candidate
    ld a,l
    cp 2 (iy)
    jr nz,pick_candidate
    ex de,hl
    pop iy
    ret

; SDCC passes the bitmap destination in HL.
_intro_unpack:
    ex de,hl
    ld hl,#_intro_packed

; -----------------------------------------------------------------------------
; ZX0 decoder by Einar Saukas & Urusergi
; "Standard" version (68 bytes only)
; -----------------------------------------------------------------------------
; Parameters:
;   HL: source address (compressed data)
;   DE: destination address (decompressing)
; -----------------------------------------------------------------------------

dzx0_standard:
        ld      bc, #0xffff               ; preserve default offset 1
        push    bc
        inc     bc
        ld      a, #0x80
dzx0s_literals:
        call    dzx0s_elias             ; obtain length
        ldir                            ; copy literals
        add     a, a                    ; copy from last offset or new offset?
        jr      c, dzx0s_new_offset
        call    dzx0s_elias             ; obtain length
dzx0s_copy:
        ex      (sp), hl                ; preserve source, restore offset
        push    hl                      ; preserve offset
        add     hl, de                  ; calculate destination - offset
        ldir                            ; copy from offset
        pop     hl                      ; restore offset
        ex      (sp), hl                ; preserve offset, restore source
        add     a, a                    ; copy from literals or new offset?
        jr      nc, dzx0s_literals
dzx0s_new_offset:
        pop     bc                      ; discard last offset
        ld      c, #0xfe                  ; prepare negative offset
        call    dzx0s_elias_loop        ; obtain offset MSB
        inc     c
        ret     z                       ; check end marker
        ld      b, c
        ld      c, (hl)                 ; obtain offset LSB
        inc     hl
        rr      b                       ; last offset bit becomes first length bit
        rr      c
        push    bc                      ; preserve new offset
        ld      bc, #1                   ; obtain length
        call    nc, dzx0s_elias_backtrack
        inc     bc
        jr      dzx0s_copy
dzx0s_elias:
        inc     c                       ; interlaced Elias gamma coding
dzx0s_elias_loop:
        add     a, a
        jr      nz, dzx0s_elias_skip
        ld      a, (hl)                 ; load another group of 8 bits
        inc     hl
        rla
dzx0s_elias_skip:
        ret     c
dzx0s_elias_backtrack:
        add     a, a
        rl      c
        rl      b
        jr      dzx0s_elias_loop
; -----------------------------------------------------------------------------


; Place any library helper code before the uninitialized C data.
.area _HOME
.area _DATA
