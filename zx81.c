#include "midi.h"
#include <string.h>

#define PORT_DATA 0x0007
#define PORT_WRITE 0x4007
#define PORT_DIRECTORY 0x6007
#define PORT_FILE 0x8007
#define PORT_READ 0xa007
#define PORT_SAVE 0xc007
#define PORT_CONTROL 0xe007
#define PORT_BUSY 0x0017
#define XP_OK 0x40
#define XP_END 0x3f
#define ROWS 8
#define NAME_BYTES 16
#define TITLE_BYTES 32

extern uint8_t port_in(uint16_t port) __sdcccall(0);
extern void port_out(uint16_t port, uint16_t value) __sdcccall(0);
extern void write_buffer(const uint8_t *data, uint16_t count) __sdcccall(0);
extern void read_buffer(uint8_t *data, uint16_t count) __sdcccall(0);
extern void video_set(uint16_t configuration);
extern void video_hires(uint16_t address);
extern void intro_unpack(uint8_t *destination);
extern bool writable(volatile uint8_t *address);

static uint8_t *display;
static uint8_t names[ROWS][NAME_BYTES], loaded[NAME_BYTES];
static uint8_t titles[ROWS][TITLE_BYTES], loaded_title[TITLE_BYTES];
static uint8_t row_count, selected;
static bool more, file_open, ready;
static uint32_t sd_pos;
static uint8_t scratch[NAME_BYTES];
static uint16_t used_channels;
static const char *status;
static uint32_t total_frames, elapsed_frames, next_update;
static uint8_t frame_rate, time_row, last_meter;
static uint32_t last_second;

/* Shared 32 KiB ZXpand RAM is mapped at 8000-9FFF in both RAM layouts. */
#define LOCAL_CACHE 4096
#define CACHE_BLOCK 192
#define CACHE_PACKET_MAX 96
static uint8_t cache_storage[LOCAL_CACHE];
static uint8_t *cache_data;
static uint16_t cache_capacity, ring_capacity;
static uint8_t cache_dir[8], cache_name[17];
static uint16_t cache_used, cache_cursor, cache_chunks, cache_chunk;
static uint16_t disk_offset, disk_length;
static bool cache_created, load_cancelled;

static uint8_t zx_char(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 0x26;
    if (c >= '0' && c <= '9')
        return c - '0' + 0x1c;
    switch (c) {
    case '.': return 0x1b;
    case '/': return 0x18;
    case '*': return 0x17;
    case '-': return 0x16;
    case '+': return 0x15;
    case ':': return 0x0e;
    default: return 0;
    }
}

static uint8_t *line(uint8_t row)
{
    /* Row zero is a blank video guard; display points to row one. */
    return display + (uint16_t)(row - 1) * 33;
}

static void text(uint8_t row, uint8_t column, const char *s)
{
    uint8_t *out = line(row) + column;
    while (*s && column++ < 32)
        *out++ = zx_char(*s++);
}

static void show_name(uint8_t row, uint8_t column, const uint8_t *name, uint8_t inverse)
{
    uint8_t *out = line(row) + column;
    while (*name && column++ < 32)
        *out++ = (*name++ & 0x3f) | inverse;
}

/* Small, consistent controls: a single inverse keycap and plain label. */
static void key_label(uint8_t row, uint8_t column, char key, const char *label)
{
    line(row)[column] = zx_char(key) | 0x80;
    text(row, column + 2, label);
}

static void divider(uint8_t row)
{
    memset(line(row) + 2, 0x16, 28);
}

static void heading(const char *title)
{
    text(1, 2, title);
    line(1)[27] = 0xb8;
    line(1)[28] = 0xa9;
    divider(2);
}

static void clear_body(void)
{
    uint8_t i;
    for (i = 1; i <= 18; ++i)
        memset(line(i), 0, 32);
}

static bool wait_ready(void)
{
    /* ZXpand signals controller busy on bit 7 of port 17h. */
    uint16_t attempts = 12000;
    do {
        if (!(port_in(PORT_BUSY) & 0x80))
            return true;
    } while (--attempts);
    return false;
}

static uint8_t command(uint16_t port, uint8_t value)
{
    port_out(port, value);
    return wait_ready() ? port_in(PORT_CONTROL) : 0xff;
}

static bool upload(const uint8_t *data, uint8_t count)
{
    port_out(PORT_DATA, 0xff);
    if (!wait_ready())
        return false;
    write_buffer(data, count);
    return wait_ready();
}

static bool download(uint8_t *data, uint8_t count)
{
    port_out(PORT_DATA, 0);
    if (!wait_ready())
        return false;
    read_buffer(data, count);
    return true;
}

static bool midi_mode(const char *s)
{
    uint8_t count = 0;
    do {
        scratch[count++] = zx_char(*s++);
    } while (*s);
    scratch[count - 1] |= 0x80;
    return upload(scratch, count) && command(PORT_CONTROL, 1) == XP_OK;
}

static bool close_file(void)
{
    if (!file_open)
        return true;
    if (command(PORT_FILE, 0x80) != XP_OK)
        return false;
    file_open = false;
    return true;
}

static bool open_read(const uint8_t *name, uint32_t *size)
{
    uint8_t count = 0;
    while (name[count++])
        ;
    if (!upload(name, count) || command(PORT_FILE, 0) != XP_OK)
        return false;
    file_open = true;
    sd_pos = 0;
    if (!download(scratch, 10)) {
        close_file();
        return false;
    }
    memcpy(size, scratch + 6, 4); /* ZX81 and firmware use little endian. */
    return true;
}

bool sd_read_at(uint32_t offset, uint8_t *dest, uint8_t count)
{
    uint32_t previous = sd_pos;
    sd_pos = UINT32_MAX;  /* A failed request may have advanced the file. */
    if (offset != previous) {
        memcpy(scratch, &offset, 4);
        /* The firmware reads four bytes. Clear the next four for host
           builds of the emulator with a wider DWORD type. */
        memset(scratch + 4, 0, 4);
        if (!upload(scratch, 8) || command(PORT_FILE, 0xd0) != XP_OK)
            return false;
    }
    if (command(PORT_READ, count) != XP_OK || !download(dest, count))
        return false;
    sd_pos = offset + count;
    return true;
}

/* A unique directory prevents existing user files from being overwritten, even
   on installations configured to overwrite on SAVE. Its files are disposable. */
static void hex4(uint8_t *out, uint16_t value)
{
    uint8_t i = 4;
    out += 4;
    do {
        *--out = 0x1c + (value & 15);
        value >>= 4;
    } while (--i);
}

static bool create_cache(void)
{
    uint8_t attempts = 64;
    uint16_t id = clock_frames();
    cache_dir[0] = 0x18;  /* Root slash */
    cache_dir[1] = 0x32;  /* M */
    cache_dir[2] = 0x35;  /* P */
    cache_dir[7] = 0;
    do {
        uint8_t result;
        hex4(cache_dir + 3, id++);
        scratch[0] = 0x15;  /* + */
        memcpy(scratch + 1, cache_dir, 8);
        if (!upload(scratch, 9))
            return false;
        result = command(PORT_DIRECTORY, 0);
        if (result == XP_OK) {
            cache_created = true;
            return true;
        }
        if (result != 0x48)
            return false;
    } while (--attempts);
    return false;
}

static void chunk_name(uint16_t index)
{
    static const uint8_t extension[] = {0x1b, 0x27, 0x2e, 0x33, 0};
    memcpy(cache_name, cache_dir, 7);
    cache_name[7] = 0x18;  /* / */
    hex4(cache_name + 8, index);
    memcpy(cache_name + 12, extension, sizeof extension);
}

static bool discard_cache(void)
{
    if (!close_file())
        return false;
    if (cache_created) {
        while (cache_chunks) {
            uint8_t result;
            chunk_name(cache_chunks - 1);
            if (!upload(cache_name, 17))
                return false;
            result = command(PORT_FILE, 0xf0);
            if (result != XP_OK && result != 0x44)
                return false;
            --cache_chunks;
        }
        if (!upload(cache_dir, 8) || command(PORT_FILE, 0xf0) != XP_OK)
            return false;
    }
    cache_created = false;
    cache_chunks = cache_used = 0;
    return true;
}

/* Return the contiguous span at a logical ring offset. */
static uint8_t *ring_span(uint16_t index, uint16_t *span)
{
    if (index < cache_capacity) {
        *span = cache_capacity - index;
        return cache_data + index;
    }
    *span = ring_capacity - index;
    return cache_storage + (index - cache_capacity);
}

/* Firmware has one open file. Suspend the source handle while saving a segment,
   then reopen it; the parser's per-track offsets and caches remain valid. */
static bool spill_cache(bool reopen)
{
    uint16_t offset = 0;
    uint32_t ignored;
    if (!close_file() || (!cache_created && !create_cache()))
        return false;
    if (cache_chunks == UINT16_MAX)
        return false;
    chunk_name(cache_chunks);
    if (!upload(cache_name, 17) || command(PORT_FILE, 1) != XP_OK)
        return false;
    file_open = true;
    ++cache_chunks;
    while (offset < cache_used) {
        uint16_t span;
        uint8_t *source = ring_span(offset, &span);
        uint16_t remaining = cache_used - offset;
        uint8_t amount = remaining > 192 ? 192 : (uint8_t)remaining;
        if (amount > span)
            amount = (uint8_t)span;
        if (stop_requested()) {
            load_cancelled = true;
            return false;
        }
        if (!upload(source, amount) || command(PORT_SAVE, amount) != XP_OK)
            return false;
        offset += amount;
    }
    if (!close_file() || !open_read(cache_name, &ignored) ||
        ignored != cache_used || !close_file())
        return false;
    cache_used = 0;
    return !reopen || open_read(loaded, &ignored);
}

static void append_cache(const uint8_t *source, uint8_t length)
{
    while (length) {
        uint16_t span;
        uint8_t *dest = ring_span(cache_used, &span);
        uint8_t amount = span < length ? (uint8_t)span : length;
        memcpy(dest, source, amount);
        cache_used += amount;
        source += amount;
        length -= amount;
    }
}

bool cache_write(uint32_t due, const uint8_t *data, uint8_t length)
{
    uint8_t hdr[5];
    if (cache_used + length + 5 > ring_capacity && !spill_cache(true))
        return false;
    memcpy(hdr, &due, 4);
    hdr[4] = length;
    append_cache(hdr, 5);
    append_cache(data, length);
    return true;
}

static bool open_chunk(void)
{
    uint32_t size;
    if (!close_file())
        return false;
    chunk_name(cache_chunk++);
    if (!open_read(cache_name, &size) || !size || size > ring_capacity)
        return false;
    disk_offset = 0;
    disk_length = (uint16_t)size;
    return true;
}

static bool disk_done(void)
{
    return cache_chunk == cache_chunks && disk_offset == disk_length;
}

/* Fill a ring ahead of the playback cursor. Open the following segment while
   queued packets still cover the next notes. */
static int8_t cache_fill(void)
{
    uint16_t index, amount, span;
    uint8_t *dest;
    if (!cache_chunks || cache_used == ring_capacity || disk_done())
        return 0;
    if (disk_offset == disk_length)
        return open_chunk() ? 1 : -1;
    index = cache_cursor + cache_used;
    if (index >= ring_capacity)
        index -= ring_capacity;
    dest = ring_span(index, &span);
    amount = disk_length - disk_offset;
    if (amount > CACHE_BLOCK)
        amount = CACHE_BLOCK;
    if (amount > span)
        amount = span;
    if (amount > ring_capacity - cache_used)
        amount = ring_capacity - cache_used;
    if (!sd_read_at(disk_offset, dest, (uint8_t)amount))
        return -1;
    disk_offset += amount;
    cache_used += amount;
    return 1;
}

int8_t cache_idle(void)
{
    if (cache_used > ring_capacity - CACHE_BLOCK)
        return 0;
    return cache_fill();
}

static bool cache_rewind(void)
{
    cache_cursor = cache_chunk = 0;
    disk_length = disk_offset = 0;
    if (cache_chunks) {
        cache_used = 0;
        while (cache_used < ring_capacity && !disk_done())
            if (cache_fill() < 0)
                return false;
        /* Open the next file before starting the clock, even if the buffer
           is already full. Avoid a directory operation during the first notes. */
        if (!disk_done() && disk_offset == disk_length && !open_chunk())
            return false;
    }
    return true;
}

static bool cache_bytes(uint8_t *out, uint8_t count)
{
    if (!cache_chunks) {
        if (count > cache_used - cache_cursor)
            return false;
    } else {
        while (count > cache_used) {
            if (disk_done() || cache_fill() < 0)
                return false;
        }
    }
    while (count) {
        uint16_t end;
        const uint8_t *src = ring_span(cache_cursor, &end);
        uint8_t amount = end < count ? (uint8_t)end : count;
        memcpy(out, src, amount);
        cache_cursor += amount;
        if (cache_chunks) {
            if (cache_cursor == ring_capacity)
                cache_cursor = 0;
            cache_used -= amount;
        }
        count -= amount;
        out += amount;
    }
    return true;
}

int16_t cache_read(uint32_t *due, uint8_t *data)
{
    uint8_t hdr[5];
    if (cache_chunks && !cache_used && disk_done())
        return 0;
    if (!cache_chunks && cache_cursor == cache_used)
        return 0;
    if (!cache_bytes(hdr, 5) || !hdr[4] || hdr[4] > CACHE_PACKET_MAX ||
        !cache_bytes(data, hdr[4]))
        return -1;
    memcpy(due, hdr, 4);
    return hdr[4];
}

uint16_t clock_frames(void)
{
    return *(volatile uint16_t *)0x4034;
}


static char key(void)
{
    uint8_t value = port_in(0xbffe);
    if (!(value & 2))
        return 'L';
    if (!(value & 1))
        return 'E';
    if (!(port_in(0xdffe) & 1))
        return 'P';
    value = port_in(0xfdfe);
    if (!(value & 1))
        return 'A';
    if (!(value & 2))
        return 'S';
    value = port_in(0x7ffe);
    if (!(value & 1))
        return 'S';
    if (!(value & 16))
        return 'B';
    if (!(port_in(0xfbfe) & 1))
        return 'Q';
    if (!(port_in(0xfefe) & 4))
        return 'X';
    return 0;
}

/* The approved 256x192 bitmap is compressed inside the .P file.
   WRX can use the low RAM bank before MIDI preparation needs that space. */
static void intro(void)
{
    uint8_t *bitmap = (uint8_t *)0x2000;
    if (cache_capacity < 8192) {
        uint16_t top = *(uint16_t *)0x4004;
        if ((top > 0xa000 && top < 0xb900) ||
            !writable((volatile uint8_t *)0xa000) ||
            !writable((volatile uint8_t *)0xb7ff))
            return;
        bitmap = (uint8_t *)0xa000;
    }
    intro_unpack(bitmap);
    video_hires((uint16_t)bitmap);
    /* Select all eight keyboard rows. Require a fresh press after
       LOAD/RUN and consume it before entering the transport controls. */
    while ((port_in(0x00fe) & 31) != 31)
        ;
    while ((port_in(0x00fe) & 31) == 31)
        ;
    while ((port_in(0x00fe) & 31) != 31)
        ;
    video_hires(0);
}

static char next_key(void)
{
    char c;
    while (key())
        ;
    do {
        c = key();
    } while (!c);
    return c;
}

bool midi_send(const uint8_t *data, uint8_t count)
{
    bool ok;
    if (!upload(data, count))
        return false;
    port_out(PORT_CONTROL, 0xc0);
    ok = wait_ready();
    while (count--) {
        uint8_t value = *data++;
        if (value >= 0x80 && value < 0xf0)
            used_channels |= (uint16_t)1 << (value & 15);
    }
    return ok;
}

static bool silence(void)
{
    uint8_t data[9];
    uint16_t mask = used_channels;
    uint8_t channel = 0;
    bool ok = true;
    while (mask) {
        if (mask & 1) {
            data[0] = data[3] = data[6] = 0xb0 | channel;
            data[1] = 64;  /* Sustain off */
            data[4] = 123; /* All notes off */
            data[7] = 120; /* All sound off */
            data[2] = data[5] = data[8] = 0;
            if (!midi_send(data, sizeof data))
                ok = false;
        }
        ++channel;
        mask >>= 1;
    }
    return ok;
}

static const char *result_text(MidiResult result)
{
    switch (result) {
    case MIDI_OK: return "READY";
    case MIDI_STOPPED: return "STOPPED";
    case MIDI_IO_ERROR: return "SD/MIDI I/O ERROR";
    case MIDI_CACHE_ERROR: return "SD CACHE ERROR";
    case MIDI_UNSUPPORTED: return "UNSUPPORTED FORMAT";
    case MIDI_TOO_MANY_TRACKS: return "MORE THAN 32 TRACKS";
    default: return "INVALID MIDI FILE";
    }
}

static void draw_time(uint8_t column, uint32_t seconds)
{
    uint8_t *out = line(time_row) + column;
    uint32_t minutes;
    uint8_t values[3];
    uint8_t i;
    if (seconds > 359999UL)
        seconds = 359999UL;
    minutes = midi_divmod(&seconds, 60);
    values[2] = (uint8_t)seconds;
    values[0] = (uint8_t)midi_divmod(&minutes, 60);
    values[1] = (uint8_t)minutes;
    for (i = 0; i < 3; ++i) {
        uint8_t tens = 0;
        while (values[i] >= 10) {
            values[i] -= 10;
            ++tens;
        }
        *out++ = 0x1c + tens;
        *out++ = 0x1c + values[i];
        if (i != 2)
            *out++ = 0x0e;
    }
}

static uint32_t displayed_seconds(uint32_t frames)
{
    /* 50.5 PAL frames per second (approximately 19.8 ms each). */
    if (frame_rate == 50) {
        if (frames > 0x01900000UL)
            return 360000UL;
        frames <<= 1;
        return midi_divmod(&frames, 101);
    }
    return midi_divmod(&frames, 60);
}

#define METER_WIDTH 28

static void position(void)
{
    uint32_t second = displayed_seconds(elapsed_frames);
    uint8_t filled = 0;
    if (ready && total_frames) {
        uint32_t frames = elapsed_frames;
        uint32_t total = total_frames;
        if (total > UINT32_MAX / METER_WIDTH) {
            total >>= 5;
            frames >>= 5;
        }
        frames = (frames << 5) - (frames << 2);
        filled = (uint8_t)midi_divmod(&frames, total);
    }
    if (second != last_second) {
        draw_time(2, second);
        last_second = second;
    }
    if (filled != last_meter) {
        uint8_t *out = line(time_row + 2) + 1;
        uint8_t i;
        /* Half-height marks create a fine rail without a large black bar. */
        *out++ = 0x05;
        for (i = 0; i < METER_WIDTH; ++i)
            *out++ = i < filled ? 0x83 : 0x09;
        *out = 0x85;
        last_meter = filled;
    }
}

void midi_progress(uint32_t elapsed)
{
    elapsed_frames = elapsed < total_frames ? elapsed : total_frames;
    if (elapsed >= next_update || elapsed_frames == total_frames) {
        position();
        next_update = elapsed + 12;
    }
}

static void home(bool playing)
{
    clear_body();
    heading("ZX81 MIDI PLAYER");
    if (ready)
        show_name(3, 2, loaded_title, 0);
    else
        text(3, 2, "NO FILE LOADED");
    text(4, 2, status);

    time_row = playing ? 6 : 8;
    text(time_row - 1, 2, "ELAPSED");
    text(time_row - 1, 22, "TOTAL");
    text(time_row, 22, "--:--:--");
    if (ready)
        draw_time(22, displayed_seconds(total_frames));
    last_second = UINT32_MAX;
    last_meter = 255;
    position();

    if (playing) {
        key_label(10, 2, 'S', "STOP / SPACE");
    } else {
        divider(12);
        key_label(13, 2, 'L', "LOAD");
        key_label(13, 18, 'P', "PLAY");
        key_label(15, 2, 'S', "STOP");
        key_label(15, 18, 'X', "EXIT");
        text(18, 2, "ZXPAND+ MIDI OUT");
    }
}

/* The classic catalog returns short FAT names and <directory> entries. */
static bool catalog_page(uint16_t skip)
{
    uint8_t count, reply;
    scratch[0] = 0;
    row_count = 0;
    more = false;
    if (!upload(scratch, 1) || command(PORT_DIRECTORY, 0) != XP_OK)
        return false;
    for (;;) {
        reply = command(PORT_DIRECTORY, 0xff);
        if (reply == XP_END)
            return true;
        if (reply != XP_OK || !download(scratch, sizeof scratch))
            return false;
        for (count = 0; count < NAME_BYTES && scratch[count]; ++count)
            if (scratch[count] >= 0x40)
                break;
        if (count < 3 || count == NAME_BYTES || scratch[count])
            continue;
        if (scratch[0] == 0x13 && scratch[count - 1] == 0x12) {
            if (scratch[1] == 0x1b)
                continue;  /* Parent has a dedicated key. */
        } else if (count < 5 || scratch[count - 4] != 0x1b ||
                   scratch[count - 3] != 0x32 ||
                   scratch[count - 2] != 0x2e ||
                   scratch[count - 1] != 0x29)
            continue;
        if (skip) {
            --skip;
            continue;
        }
        if (row_count == ROWS) {
            more = true;
            return true;
        }
        memcpy(names[row_count++], scratch, count + 1);
    }
}

/* Optional fixed-size records contain a zero-padded alias and a title.
   The title uses 0x40 for spaces so that zero remains its terminator. */
static bool same_name(const uint8_t *a, const uint8_t *b)
{
    while (*a == *b) {
        if (!*a)
            return true;
        ++a;
        ++b;
    }
    return false;
}

static void read_titles(void)
{
    static const uint8_t index_name[] = {
        0x32,0x2e,0x29,0x2e,0x33,0x26,0x32,0x2a,0x1b,0x27,0x2e,0x33,0
    };
    static uint8_t record[NAME_BYTES + TITLE_BYTES];
    uint8_t i;
    uint32_t size;
    memset(titles, 0, sizeof titles);
    if (!open_read(index_name, &size))
        return;
    if (size <= 65535UL) {
        uint16_t left = (uint16_t)size;
        while (left >= sizeof record &&
               command(PORT_READ, sizeof record) == XP_OK &&
               download(record, sizeof record)) {
            for (i = 0; i < row_count; ++i)
                if (same_name(names[i], record)) {
                    memcpy(titles[i], record + NAME_BYTES, TITLE_BYTES);
                    titles[i][30] = 0;
                    break;
                }
            left -= sizeof record;
        }
    }
    close_file();
}

static bool change_directory(const uint8_t *name)
{
    uint8_t i = 0;
    do {
        scratch[i] = name[i];
        ++i;
    } while (name[i] && name[i] != 0x12);
    scratch[0] = 0x12;
    scratch[i] = 0;
    return upload(scratch, i + 1) && command(PORT_DIRECTORY, 0) == XP_OK;
}

static void load_selected(void)
{
    uint32_t size;
    MidiResult result;
    ready = false;
    elapsed_frames = total_frames = 0;
    status = "SD OPEN ERROR";
    if (!discard_cache())
        return;
    memcpy(loaded, names[selected], NAME_BYTES);
    memcpy(loaded_title, titles[selected], TITLE_BYTES);
    if (!loaded_title[0])
        memcpy(loaded_title, loaded, NAME_BYTES);
    if (!open_read(loaded, &size)) {
        /* ZXpand firmware variants use different escapes for FAT '~'.
           Try the ZX81 and ZX80 power tokens, raw escape, then '$'. */
        static const uint8_t escapes[] = {0xd8, 0xe2, 0x7f, 0x0d, 0};
        const uint8_t *escape = escapes;
        if (loaded[6] != 0x0f || loaded[8] != 0x1b ||
            (uint8_t)(loaded[7] - 0x1c) > 9)
            return;
        while (*escape) {
            loaded[6] = *escape++;
            if (open_read(loaded, &size))
                goto opened;
        }
        status = "RENAME TO 8.3";
        return;
    }
opened:
    load_cancelled = false;
    clear_body();
    heading("LOAD MIDI");
    show_name(3, 2, loaded_title, 0);
    text(4, 2, "PREPARING MIDI");
    key_label(5, 2, 'S', "CANCEL");
    /* Compact five-row preparation UI, leaving more time for checking MIDI. */
    video_set(frame_rate == 60 ? 0x6707 : 0x7f07);
    result = midi_load(size, frame_rate == 60 ? 16667 : 19800, &total_frames);
    if (result == MIDI_OK) {
        if (cache_created && cache_used && !spill_cache(false))
            result = MIDI_CACHE_ERROR;
        else if (!close_file())
            result = MIDI_IO_ERROR;
    }
    if (load_cancelled)
        result = MIDI_STOPPED;
    video_set(frame_rate == 60 ? 0x1f19 : 0x3719);
    status = result == MIDI_STOPPED ? "LOAD CANCELLED" : result_text(result);
    ready = result == MIDI_OK;
    if (!ready)
        discard_cache();
}

static void browser(void)
{
    uint16_t page = 0;
    char c;
    uint8_t i;
    selected = 0;
    for (;;) {
        clear_body();
        heading("LOAD MIDI FROM SD");
        text(3, 2, "READING SD");
        if (!catalog_page(page)) {
            status = "SD DIR ERROR";
            return;
        }
        memset(line(3), 0, 32);
        read_titles();
        if (!row_count)
            text(4, 2, "EMPTY DIRECTORY");
        if (row_count && selected >= row_count)
            selected = row_count - 1;
        for (;;) {
            for (i = 0; i < row_count; ++i) {
                uint8_t row = i + 4;
                memset(line(row), 0, 32);
                show_name(row, 2, titles[i][0] ? titles[i] : names[i],
                          i == selected ? 0x80 : 0);
            }
            divider(13);
            key_label(14, 2, 'Q', "UP");
            key_label(14, 12, 'A', "DOWN");
            key_label(14, 22, 'B', "PARENT");
            text(16, 2, "ENTER OPEN / LOAD");
            text(17, 2, "SPACE BACK");
            c = next_key();
            if (c == 'S' || c == 'X')
                return;
            if (c == 'B' || (c == 'E' && row_count && names[selected][0] == 0x13)) {
                static const uint8_t parent[] = {0x13, 0x1b, 0x1b, 0x12, 0};
                if (change_directory(c == 'B' ? parent : names[selected])) {
                    page = selected = 0;
                    break;
                }
                text(3, 2, "SD DIR ERROR");
            } else if (c == 'E' && row_count) {
                load_selected();
                return;
            }
            if (c == 'A') {
                if (selected + 1 < row_count)
                    ++selected;
                else if (more && page <= UINT16_MAX - ROWS) {
                    page += ROWS;
                    selected = 0;
                    break;
                }
            } else if (c == 'Q') {
                if (selected)
                    --selected;
                else if (page) {
                    page -= ROWS;
                    selected = ROWS - 1;
                    break;
                }
            }
        }
    }
}

static void play(void)
{
    MidiResult result;
    bool quiet, closed;
    uint16_t stopped_at;
    if (!ready) {
        status = "LOAD MIDI FIRST";
        return;
    }
    if (!cache_rewind()) {
        close_file();
        status = "SD CACHE ERROR";
        return;
    }
    if (!midi_mode("OPEN MIDI")) {
        close_file();
        status = "MIDI OPEN ERROR";
        return;
    }
    used_channels = 0;
    elapsed_frames = next_update = 0;
    status = "PLAYING";
    home(true);
    /* 12 visible rows give the CPU more border time without changing the
       length of the video frame: 12 fewer rows, 48 extra lines per border. */
    video_set(frame_rate == 60 ? 0x4f0d : 0x670d);
    result = midi_play(total_frames);
    quiet = silence();
    close_file();
    /* Allow the queued UART bytes to reach the receiver before closing. */
    stopped_at = clock_frames();
    while (((stopped_at - clock_frames()) & 0x7fff) < 7)
        ;
    closed = midi_mode("CLOSE SERIAL");
    video_set(frame_rate == 60 ? 0x1f19 : 0x3719);
    status = quiet && closed ? (result == MIDI_OK ? "FINISHED" : result_text(result))
                             : "MIDI OUT ERROR";
}

void main(void)
{
    char c;
    display = *(uint8_t **)0x400c + 1;
    /* A ROM editor may have expanded the first row since the last run.
       Clear its characters, then find the first expanded UI row. */
    while (*display != 0x76)
        *display++ = 0;
    ++display;
    file_open = ready = cache_created = false;
    cache_data = cache_storage;
    cache_capacity = LOCAL_CACHE;
    if (writable((volatile uint8_t *)0x2000) && writable((volatile uint8_t *)0x3fff)) {
        cache_data = (uint8_t *)0x2000;
        cache_capacity = 8192;
    }
    ring_capacity = cache_capacity == LOCAL_CACHE ? LOCAL_CACHE : cache_capacity + LOCAL_CACHE;
    cache_chunks = cache_used = 0;
    elapsed_frames = total_frames = 0;
    frame_rate = *(volatile uint8_t *)0x4028 < 40 ? 60 : 50;
    status = "L TO LOAD MIDI";
    intro();
    for (;;) {
        home(false);
        c = next_key();
        if (c == 'L')
            browser();
        else if (c == 'P')
            play();
        else if (c == 'S')
            status = "STOPPED";
        else if (c == 'X') {
            discard_cache();
            while (key())
                ;
            return;
        }
    }
}
