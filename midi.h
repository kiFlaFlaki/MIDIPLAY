#ifndef MIDI_H
#define MIDI_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MIDI_OK, MIDI_INVALID, MIDI_UNSUPPORTED, MIDI_TOO_MANY_TRACKS,
    MIDI_IO_ERROR, MIDI_STOPPED, MIDI_CACHE_ERROR
} MidiResult;

/* A single open file is supplied by the platform. */
bool sd_read_at(uint32_t offset, uint8_t *dest, uint8_t count);
bool midi_send(const uint8_t *data, uint8_t count);
bool stop_requested(void);
uint16_t clock_frames(void);

/* Report elapsed video frames while playing, including the final position. */
void midi_progress(uint32_t elapsed);

MidiResult midi_load(uint32_t size, uint16_t frame_us, uint32_t *duration);
/* Cache packets at load; read them sequentially during playback.
   A read returns payload length, zero at EOF or -1 on an I/O failure. */
bool cache_write(uint32_t due, const uint8_t *data, uint8_t length);
int16_t cache_read(uint32_t *due, uint8_t *data);
/* -1 on error, 0 when idle, 1 after performing an SD operation. */
int8_t cache_idle(void);
MidiResult midi_play(uint32_t duration);
uint32_t midi_divmod(uint32_t *value, uint32_t divisor);

#endif
