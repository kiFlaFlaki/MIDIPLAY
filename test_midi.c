#include "midi.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t input[1024];
static uint16_t size;
static uint8_t messages[10][3];
static uint8_t lengths[10], sent;
static uint16_t times[10], elapsed, stop_frame;
static bool read_fault, send_fault, cache_fault;
static struct { uint32_t due; uint8_t bytes[96], len; } prepared[10];
static uint8_t prepared_count, prepared_cursor;
static uint32_t duration, progress;

bool sd_read_at(uint32_t offset, uint8_t *dest, uint8_t count)
{
    assert(count <= 192 && offset + count <= size);
    if (read_fault)
        return false;
    memcpy(dest, input + offset, count);
    return true;
}

bool midi_send(const uint8_t *data, uint8_t count)
{
    if (send_fault)
        return false;
    while (count) {
        uint8_t len = (data[0] >> 4) == 12 || (data[0] >> 4) == 13 ? 2 : 3;
        assert(sent < 10 && count >= len);
        memcpy(messages[sent], data, len);
        times[sent] = elapsed;
        lengths[sent++] = len;
        data += len;
        count -= len;
    }
    return true;
}

bool cache_write(uint32_t due, const uint8_t *data, uint8_t length)
{
    if (cache_fault)
        return false;
    assert(prepared_count < 10 && length <= 96);
    prepared[prepared_count].due = due;
    prepared[prepared_count].len = length;
    memcpy(prepared[prepared_count++].bytes, data, length);
    return true;
}

int16_t cache_read(uint32_t *due, uint8_t *data)
{
    if (cache_fault)
        return -1;
    if (prepared_cursor == prepared_count)
        return 0;
    *due = prepared[prepared_cursor].due;
    memcpy(data, prepared[prepared_cursor].bytes, prepared[prepared_cursor].len);
    return prepared[prepared_cursor++].len;
}

int8_t cache_idle(void)
{
    return cache_fault ? -1 : 0;
}

static MidiResult load(uint32_t bytes, uint16_t frame_us)
{
    prepared_count = 0;
    return midi_load(bytes, frame_us, &duration);
}

static MidiResult play(void)
{
    prepared_cursor = 0;
    return midi_play(duration);
}

bool stop_requested(void)
{
    return elapsed >= stop_frame;
}

uint16_t clock_frames(void)
{
    /* Frame counter runs backwards and starts immediately before wrap. */
    return (3 - elapsed++) & 0x7fff;
}

void midi_progress(uint32_t frames)
{
    progress = frames;
}

static void begin(uint8_t format, uint8_t tracks)
{
    static const uint8_t header[] = {
        'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,100
    };
    memcpy(input, header, sizeof header);
    input[9] = format;
    input[11] = tracks;
    size = sizeof header;
    elapsed = sent = 0;
    duration = progress = 0;
    stop_frame = UINT16_MAX;
    read_fault = send_fault = cache_fault = false;
}

static void add_track(const uint8_t *data, uint16_t count)
{
    memcpy(input + size, "MTrk\0\0", 6);
    input[size + 6] = count >> 8;
    input[size + 7] = count;
    memcpy(input + size + 8, data, count);
    size += count + 8;
}

int main(void)
{
    static const uint8_t tempo_track[] = {
        50, 0xff, 0x51, 3, 0x0f, 0x42, 0x40,   /* 1 second per quarter note */
        50, 0xff, 0x2f, 0
    };
    static const uint8_t note_track[] = {
         0, 0xc3, 5,
         0, 0x93, 60, 90,
        20, 64, 90,                            /* Running status */
        40, 0x83, 60, 0,
        10, 64, 0,
         0, 0xff, 0x2f, 0
    };
    static const uint8_t bad_vlq[] = {0x81, 0x80, 0x80, 0x80, 0, 0xff, 0x2f, 0};
    static const uint8_t bad_running[] = {0, 60, 90, 0, 0xff, 0x2f, 0};
    static const uint8_t long_pause[] = {
        0, 0x90, 60, 90, 0xff, 0xff, 0xff, 0x7f, 0x80, 60, 0, 0, 0xff, 0x2f, 0
    };
    uint8_t boundary[269] = {0, 0xff, 1, 0x82, 0};
    const uint8_t tail[] = {0, 0x90, 60, 90, 0, 0xff, 0x2f, 0};

    begin(1, 2);
    add_track(tempo_track, sizeof tempo_track);
    add_track(note_track, sizeof note_track);
    assert(load(size, 20000) == MIDI_OK);
    assert(duration == 38 && !sent && !progress);
    assert(prepared_count == 4 && prepared[0].len == 5);
    read_fault = true;
    assert(play() == MIDI_OK && sent == 5);
    assert(progress == duration);
    assert(lengths[0] == 2 && messages[0][0] == 0xc3);
    assert(messages[2][0] == 0x93 && messages[2][1] == 64);
    assert(messages[4][0] == 0x83 && messages[4][1] == 64);
    assert(times[2] == 6 && times[3] == 19 && times[4] == 24);
    sent = elapsed = 0;
    read_fault = false;
    assert(load(size, 16667) == MIDI_OK && duration == 45);
    assert(play() == MIDI_OK && sent == 5);
    assert(progress == duration);
    assert(times[2] == 7 && times[3] == 22 && times[4] == 28);
    send_fault = true;
    assert(play() == MIDI_IO_ERROR);
    cache_fault = true;
    assert(play() == MIDI_CACHE_ERROR);
    assert(load(size, 20000) == MIDI_CACHE_ERROR);

    begin(0, 1);
    /* Text metadata spans the largest cache boundary, requiring a seek
       when parsing the next channel event. */
    memcpy(boundary + 261, tail, sizeof tail);
    add_track(boundary, sizeof boundary);
    assert(load(size - 1, 20000) == MIDI_INVALID);
    assert(load(size, 20000) == MIDI_OK);
    assert(play() == MIDI_OK && sent == 1);

    begin(0, 1);
    add_track(long_pause, sizeof long_pause);
    assert(load(size, 20000) == MIDI_OK);
    assert(duration == 67108864UL);
    stop_frame = 10;
    assert(play() == MIDI_STOPPED && sent == 1);
    assert(progress > 0 && progress < duration);

    /* Long delta, non-integral frame conversion and tempo changes. */
    {
        static const uint8_t long_tempo[] = {
            0, 0xff, 0x51, 3, 0x07, 0xa1, 0x21,
            0x81, 0x00, 0xff, 0x51, 3, 0x0f, 0x42, 0x41,
            0x82, 0x00, 0xff, 0x2f, 0
        };
        uint64_t units = 128ULL * 500001 + 256ULL * 1000001;
        begin(0, 1);
        add_track(long_tempo, sizeof long_tempo);
        assert(load(size, 20000) == MIDI_OK);
        assert(duration == (units + 1999999) / 2000000);
        assert(load(size, 16667) == MIDI_OK);
        assert(duration == (units + 1666699) / 1666700);
    }

    begin(1, 32);
    for (uint8_t i = 0; i < 31; ++i) {
        const uint8_t end[] = {i, 0xff, 0x2f, 0};
        add_track(end, sizeof end);
    }
    {
        const uint8_t last[] = {0, 0x9f, 72, 90, 40, 0x8f, 72, 0,
                                0, 0xff, 0x2f, 0};
        add_track(last, sizeof last);
    }
    assert(load(size, 20000) == MIDI_OK && duration == 10);
    assert(play() == MIDI_OK && sent == 2 && messages[0][0] == 0x9f);
    begin(1, 33);
    assert(load(size, 20000) == MIDI_TOO_MANY_TRACKS);

    begin(0, 1);
    add_track(bad_vlq, sizeof bad_vlq);
    assert(load(size, 20000) == MIDI_INVALID);
    assert(play() == MIDI_INVALID);
    begin(0, 1);
    add_track(bad_running, sizeof bad_running);
    assert(load(size, 20000) == MIDI_INVALID);
    input[12] = 0xe7;
    assert(load(size, 20000) == MIDI_UNSUPPORTED);
    read_fault = true;
    assert(load(size, 20000) == MIDI_IO_ERROR);

    puts("MIDI parser and scheduler checks passed");
    return 0;
}
