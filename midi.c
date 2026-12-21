#include "midi.h"

#define MAX_TRACKS 32
#define HEADER_CACHE_SIZE 88
#define PACKET_SIZE 96

typedef struct {
    uint8_t ended;  /* 0 = active, 1 = end event pending, 2 = finished */
    uint32_t tick;
    uint32_t pos, end, tempo;
    uint8_t count, index;
    uint8_t running, message[3], length;
    uint8_t *cache;
} Track;

/* The Z80 selector compares the leading state and little-endian tick
   directly, avoiding repeated compiler-generated long comparisons. */
uint32_t midi_merge_tick;
#ifdef __SDCC
#include <stddef.h>
_Static_assert(offsetof(Track, tick) == 1, "Z80 track tick offset");
_Static_assert(sizeof(Track) == 26, "Z80 track stride");
_Static_assert(offsetof(Track, cache) == 24, "Z80 track cache offset");
extern Track *midi_pick_track(Track *first, Track *limit, Track *previous) __sdcccall(0);
extern void midi_track_buffers(Track *first, Track *limit, uint16_t size) __sdcccall(0);
#else
static Track *midi_pick_track(Track *first, Track *limit, Track *previous)
{
    Track *t, *event = 0;
    for (t = previous; t && t != limit; ++t)
        if (t->ended != 2 && t->tick == midi_merge_tick)
            return t;
    for (t = first; t != limit; ++t)
        if (t->ended != 2 && (!event || t->tick < event->tick))
            event = t;
    return event;
}
static void midi_track_buffers(Track *first, Track *limit, uint16_t size)
{
    uint8_t *buffer = (uint8_t *)limit;
    for (; first != limit; ++first) {
        first->cache = buffer;
        buffer += size;
    }
}
#endif

/* Only active tracks occupy descriptors. The rest of the same workspace
   holds their input caches, so doubling the track limit costs no extra RAM. */
static union {
    Track tracks[MAX_TRACKS];
    uint8_t bytes[MAX_TRACKS * (sizeof(Track) + 32)];
} track_workspace;
#define tracks track_workspace.tracks

static Track header_reader;
static uint8_t header_cache[HEADER_CACHE_SIZE], cache_size;
static uint8_t track_count;
static uint16_t division;
static MidiResult error;
static uint8_t packet[PACKET_SIZE], packet_count;

/* A cached read normally needs only the index and the buffer pointer.
   Keep the more expensive SD refill in a separate routine. */
#ifdef __SDCC
_Static_assert(offsetof(Track, count) == 17, "Z80 track count offset");
_Static_assert(offsetof(Track, index) == 18, "Z80 track index offset");
_Static_assert(offsetof(Track, tempo) == 13, "Z80 track tempo offset");
_Static_assert(offsetof(Track, running) == 19, "Z80 track running status offset");
_Static_assert(offsetof(Track, message) == 20, "Z80 track message offset");
_Static_assert(offsetof(Track, length) == 23, "Z80 track message length offset");
extern int16_t midi_byte(Track *t);
extern bool midi_next_event(Track *t);
#define byte midi_byte
#define next_event midi_next_event
#else
#define next_event midi_next_event_slow
#endif

int16_t midi_refill_byte(Track *t)
{
    uint32_t remaining;
    uint8_t length;
    if (error != MIDI_OK)
        return -1;
    if (t->pos == t->end) {
        error = MIDI_INVALID;
        return -1;
    }
    if (stop_requested()) {
        error = MIDI_STOPPED;
        return -1;
    }
    remaining = t->end - t->pos;
    length = remaining < cache_size ? (uint8_t)remaining : cache_size;
    if (!sd_read_at(t->pos, t->cache, length)) {
        error = MIDI_IO_ERROR;
        return -1;
    }
    t->pos += length;
    t->index = 1;
    t->count = length;
    return t->cache[0];
}

#ifndef __SDCC
static int16_t byte(Track *t)
{
    if (t->index == t->count)
        return midi_refill_byte(t);
    return t->cache[t->index++];
}
#endif

static uint32_t logical_position(const Track *t)
{
    return t->pos - (t->count - t->index);
}

static bool skip(Track *t, uint32_t count)
{
    uint8_t cached = t->count - t->index;
    if (count <= cached) {
        t->index += (uint8_t)count;
        return true;
    }
    count -= cached;
    if (count > t->end - t->pos) {
        error = MIDI_INVALID;
        return false;
    }
    t->pos += count;
    t->index = t->count = 0;
    return true;
}

static uint32_t big_endian(Track *t, uint8_t count)
{
    uint32_t value = 0;
    while (count--)
        value = (value << 8) | (uint8_t)byte(t);
    return value;
}

static uint32_t variable_length(Track *t)
{
    int16_t next = byte(t);
    uint32_t value;
    uint8_t i;
    if (next < 0)
        return 0;
    if (next < 128)
        return (uint8_t)next;
    value = next & 127;
    for (i = 0; i < 3; ++i) {
        next = byte(t);
        if (next < 0)
            return 0;
        value = (value << 7) | (next & 127);
        if (next < 128)
            return value;
    }
    error = MIDI_INVALID;
    return 0;
}

static void reset_track(Track *t)
{
    t->count = t->index = 0;
    t->tick = 0;
    t->running = 0;
    t->ended = false;
}

bool midi_next_event_slow(Track *t)
{
    uint32_t delta = variable_length(t);
    int16_t first = byte(t);
    uint8_t status;
    uint8_t kind;
    uint8_t i;
    t->length = 0;
    t->tempo = 0;
    if (error != MIDI_OK)
        return false;
    if (delta > UINT32_MAX - t->tick) {
        error = MIDI_UNSUPPORTED;
        return false;
    }
    t->tick += delta;
    status = first < 128 ? t->running : (uint8_t)first;
    if (status >= 0x80 && status < 0xf0) {
        t->running = status;
        t->message[0] = status;
        kind = status >> 4;
        t->length = (kind == 0xc || kind == 0xd) ? 2 : 3;
        for (i = 1; i < t->length; ++i) {
            int16_t data = (i == 1 && first < 128) ? first : byte(t);
            if (data < 0)
                return false;
            if (data >= 128)
                goto invalid;
            t->message[i] = (uint8_t)data;
        }
        return true;
    }

    t->running = 0;
    if (status == 0xf0 || status == 0xf7) {
        uint32_t count = variable_length(t);
        return error == MIDI_OK && skip(t, count);
    }
    if (status == 0xff) {
        int16_t type = byte(t);
        uint32_t count = variable_length(t);
        if (error != MIDI_OK)
            return false;
        if (type >= 128)
            goto invalid;
        if (type == 0x2f) {
            if (count || t->pos != t->end || t->index != t->count)
                goto invalid;
            t->ended = true;
        } else if (type == 0x51) {
            if (count != 3)
                goto invalid;
            t->tempo = big_endian(t, 3);
            if (error != MIDI_OK)
                return false;
            if (!t->tempo)
                goto invalid;
        } else {
            return skip(t, count);
        }
        return true;
    }

invalid:
    error = MIDI_INVALID;
    return false;
}

static MidiResult timeline(uint16_t frame_us, uint32_t *duration);

MidiResult midi_load(uint32_t size, uint16_t frame_us, uint32_t *duration)
{
    Track *header = &header_reader;
    uint32_t length;
    uint32_t tag;
    uint16_t format, count;
    uint8_t found = 0;
    error = MIDI_OK;
    track_count = 0;
    *duration = 0;
    header->pos = 0;
    header->end = size;
    header->cache = header_cache;
    cache_size = HEADER_CACHE_SIZE;
    reset_track(header);

    tag = big_endian(header, 4);
    length = big_endian(header, 4);
    if (error != MIDI_OK)
        return error;
    if (tag != 0x4d546864UL || length < 6 || length > size - 8)
        return MIDI_INVALID;
    format = (uint16_t)big_endian(header, 2);
    count = (uint16_t)big_endian(header, 2);
    division = (uint16_t)big_endian(header, 2);
    if (error != MIDI_OK)
        return error;
    if (format > 1 || (division & 0x8000))
        return MIDI_UNSUPPORTED;
    if (!division || !count || (format == 0 && count != 1))
        return MIDI_INVALID;
    if (count > MAX_TRACKS)
        return MIDI_TOO_MANY_TRACKS;
    skip(header, length - 6);

    while (logical_position(header) < size) {
        uint32_t offset;
        tag = big_endian(header, 4);
        length = big_endian(header, 4);
        if (error != MIDI_OK)
            return error;
        offset = logical_position(header);
        if (!skip(header, length))
            return error;
        if (tag == 0x4d54726bUL) {
            Track *t;
            if (found == count)
                return MIDI_INVALID;
            t = &tracks[found++];
            t->pos = offset;
            t->end = offset + length;
        }
    }
    if (found != count)
        return MIDI_INVALID;
    track_count = found;
    error = timeline(frame_us, duration);
    if (error != MIDI_OK)
        track_count = 0;
    return error;
}

static MidiResult wait_until(uint32_t deadline, uint32_t *elapsed, uint16_t *previous)
{
    do {
        uint16_t frame = clock_frames();
        if (frame != *previous) {
            *elapsed += (uint16_t)(*previous - frame) & 0x7fff;
            *previous = frame;
            if (*elapsed < deadline) {
                int8_t activity = cache_idle();
                if (activity < 0)
                    return MIDI_CACHE_ERROR;
                if (!activity && deadline - *elapsed > 1)
                    midi_progress(*elapsed);
            }
        }
        if (stop_requested()) {
            midi_progress(*elapsed);
            return MIDI_STOPPED;
        }
    } while (*elapsed < deadline);
    return MIDI_OK;
}

/* SDCC's generic long arithmetic helpers use the ZX81 display register IX.
   These unsigned operations keep IX available to the SLOW display routine. */
static uint32_t multiply_time(uint32_t time, uint16_t ticks)
{
    uint32_t result = 0;
    while (ticks) {
        if (ticks & 1)
            result += time;
        ticks >>= 1;
        time <<= 1;
    }
    return result;
}

uint32_t midi_divmod(uint32_t *fraction, uint32_t unit)
{
    uint32_t remainder = *fraction;
    uint32_t frames = 0;
    uint32_t bit = 1;
    while (unit <= (remainder >> 1)) {
        unit <<= 1;
        bit <<= 1;
    }
    do {
        if (remainder >= unit) {
            remainder -= unit;
            frames |= bit;
        }
        unit >>= 1;
        bit >>= 1;
    } while (bit);
    *fraction = remainder;
    return frames;
}

/* Accumulate a delta in frame units using bounded 32-bit arithmetic.
   The binary calculation also handles long rests efficiently during loading. */
static bool advance(uint32_t delta, uint32_t tempo, uint32_t unit,
                    uint32_t *deadline, uint32_t *fraction)
{
    uint32_t frames = 0, remainder = 0;
    uint32_t extra;
    /* Short deltas dominate MIDI files. Their product with a 24-bit tempo
       and the carried fraction fits in 32 bits, so divide only once. */
    if (delta <= 127) {
        remainder = multiply_time(tempo, (uint16_t)delta);
    } else {
        uint8_t bits = 32;
        while (!(delta & 0x80000000UL)) {
            delta <<= 1;
            --bits;
        }
        do {
            if (frames > (UINT32_MAX >> 1))
                return false;
            frames <<= 1;
            remainder <<= 1;
            if (delta & 0x80000000UL)
                remainder += tempo;
            delta <<= 1;
            if (remainder >= unit) {
                extra = midi_divmod(&remainder, unit);
                if (frames > UINT32_MAX - extra)
                    return false;
                frames += extra;
            }
        } while (--bits);
    }
    remainder += *fraction;
    if (remainder >= unit) {
        extra = midi_divmod(&remainder, unit);
        if (frames > UINT32_MAX - extra)
            return false;
        frames += extra;
    }
    if (frames >= UINT32_MAX - *deadline)
        return false;
    *deadline += frames;
    *fraction = remainder;
    return true;
}

/* A non-null duration requests validation and a tempo-aware dry run.
   Both passes merge identical events in the same track order. */
static bool store_packet(uint32_t due)
{
    if (packet_count && !cache_write(due, packet, packet_count))
        return false;
    packet_count = 0;
    return true;
}

/* Merge and compile the complete SMF before playback starts. */
static MidiResult timeline(uint16_t frame_us, uint32_t *duration)
{
    uint32_t unit = multiply_time(frame_us, division);
    uint32_t tempo = 500000UL;
    uint32_t deadline = 0, fraction = 0;
    uint32_t packet_due = 0;
    Track *limit = tracks + track_count;
    Track *event = 0, *t;
    error = MIDI_OK;
    packet_count = 0;
    midi_merge_tick = 0;
    if (!track_count || !frame_us)
        return MIDI_INVALID;
    cache_size = track_count <= 8 ? 192 : track_count <= 16 ? 88 :
                 track_count <= 24 ? 48 : 32;
    midi_track_buffers(tracks, limit, cache_size);
    for (t = tracks; t != limit; ++t) {
        reset_track(t);
        if (!next_event(t))
            return error;
    }

    for (;;) {
        uint32_t delta, due;
        event = midi_pick_track(tracks, limit, event);
        if (!event)
            break;

        delta = event->tick - midi_merge_tick;
        midi_merge_tick = event->tick;
        if (delta && !advance(delta, tempo, unit, &deadline, &fraction))
            return MIDI_UNSUPPORTED;
        due = deadline + (fraction != 0);

        if (packet_count && (due != packet_due || packet_count > PACKET_SIZE - 3))
            if (!store_packet(packet_due))
                return MIDI_CACHE_ERROR;
        if (stop_requested())
            return MIDI_STOPPED;
        if (event->tempo)
            tempo = event->tempo;
        if (event->length) {
            uint8_t i;
            packet_due = due;
            for (i = 0; i < event->length; ++i)
                packet[packet_count++] = event->message[i];
        }
        if (event->ended)
            event->ended = 2;
        else if (!next_event(event))
            return error;
    }
    if (!store_packet(packet_due))
        return MIDI_CACHE_ERROR;
    *duration = deadline + (fraction != 0);
    return MIDI_OK;
}

MidiResult midi_play(uint32_t duration)
{
    uint32_t due, elapsed = 0;
    if (!track_count)
        return MIDI_INVALID;
    int16_t length = cache_read(&due, packet);
    uint16_t frame = clock_frames();
    MidiResult result;
    while (length > 0) {
        result = wait_until(due, &elapsed, &frame);
        if (result != MIDI_OK)
            return result;
        if (!midi_send(packet, (uint8_t)length))
            return MIDI_IO_ERROR;
        midi_progress(elapsed);
        length = cache_read(&due, packet);
    }
    if (length < 0)
        return MIDI_CACHE_ERROR;
    result = wait_until(duration, &elapsed, &frame);
    if (result != MIDI_OK)
        return result;
    midi_progress(duration);
    return MIDI_OK;
}
