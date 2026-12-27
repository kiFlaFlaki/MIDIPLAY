# MIDIPLAY

**Standard MIDI File player for the Sinclair ZX81 and ZXpand+ MIDI OUT.**

MIDIPLAY plays MIDI files directly from an SD card through a MIDI-capable ZXpand+ serial interface connected to an external keyboard, synthesizer or sound module. It provides a native ZX81 graphical introduction, file browser and transport controls.

Created by **kiFla · 2026**.

![MIDIPLAY WRX introduction](intro-preview.png)

## Features

- Standard MIDI File (SMF) formats 0 and 1, with up to 32 tracks.
- Supports all 16 MIDI channels on the physical MIDI OUT port.
- Tempo changes, PPQN timing and MIDI running status.
- SD card browser with subdirectories, parent navigation and paged lists.
- Load, play, stop, replay and exit controls.
- Elapsed and total playing time, with a graphical progress indicator.
- MIDI preparation and timed packet buffering for steady playback.
- PAL and NTSC ZX81 video-clock support.
- Sustain-off, all-notes-off and all-sound-off on stop or completion.
- Optional long-filename title index for the SD card.

## Screenshots

| SD card browser | MIDI player |
| --- | --- |
| ![SD card browser with MIDI files and directories](browser-screenshot.png) | ![MIDI player ready to play a file](player-screenshot.png) |

**Playback in progress**

![MIDI playback with elapsed and total time and a progress bar](playback-screenshot.png)

Screenshots captured in the ZX81 emulator using an example MIDI collection.

## Hardware requirements

- Sinclair ZX81 or compatible Timex/Sinclair TS1000.
- ZXpand+ with 32 KiB RAM and firmware supporting MIDI-rate serial output.
- MIDI OUT adapter, such as a Super Serial Card MIDI port.
- External MIDI synthesizer, sound module or MIDI keyboard.
- FAT-formatted SD card. Larger MIDI files require writable storage for temporary playback-cache files.

## Installation

1. Download [MIDIPLAY.P](MIDIPLAY.P) or the [latest release](https://github.com/kiFlaFlaki/MIDIPLAY/releases/latest).
2. Copy `MIDIPLAY.P` and your `.MID` files to the ZXpand+ SD card.
3. Insert the card and enter the following on the ZX81.

   ```basic
   LOAD "MIDIPLAY"
   ```

4. Press any key at the introduction to open the player.
5. Press **L** to choose a MIDI file. After preparation completes, press **P** to play.

The included [DEMO.MID](DEMO.MID) is a short original test tune. The introduction is embedded in the `.P` program. No separate bitmap file is needed on the SD card.

## Controls

| Key | Function |
| --- | --- |
| **L** | Open the SD card browser |
| **Q / A** | Move up or down through files and directories |
| **ENTER** | Open the selected directory or load the selected MIDI file |
| **B** | Return to the parent directory |
| **P** | Play the prepared MIDI file from the beginning |
| **S / SPACE** | Stop playback, cancel preparation or leave the browser |
| **X** | Exit to BASIC from the main screen |

Directories appear in angle brackets. The elapsed time stops when playback stops and resets at the next play command.

## MIDI compatibility

MIDIPLAY merges up to 32 tracks from an SMF format 0 or 1 file. MIDI channel messages retain their original channel numbers, from 1 to 16. The single MIDI 1.0 output supports 16 independent channels, even when a file contains more tracks.

Supported files use PPQN division and may include tempo changes, running status, program changes, controller messages, pitch bends and notes. Format 2 and SMPTE timing are unsupported. SysEx and non-tempo metadata are skipped, and separate MIDI-port routing is unavailable.

### SD card directories and long filenames

The standard ZXpand+ filesystem supports FAT 8.3 filenames. Ordinary short names such as `SONG01.MID` work directly. A long FAT filename may appear as a shortened alias, for example `WATERP?2.MID`. MIDIPLAY tries available firmware alias escapes. Compatibility varies by firmware revision.

For reliable access to long filenames, use the included [prepare_sd.py](prepare_sd.py) utility on a computer:

```sh
python3 prepare_sd.py "/path/to/original collection" "/path/to/new collection"
```

The destination must be a new directory. The utility copies MIDI files and subdirectories under unique 8.3-compatible names and creates `MIDINAME.BIN` title indexes. Copy the prepared collection to the SD card, keeping each index beside its MIDI files. Original titles are displayed in uppercase using the ZX81 character set, up to 30 characters. The source collection stays intact.

## Playback and performance

Loading a MIDI file validates it, merges its tracks and calculates timestamped MIDI packets before playback starts. Events due during the same video frame are grouped. Playback uses a read-ahead cache and a compact screen to leave processing time for MIDI output.

Version 1.0.2 accelerates cached MIDI event decoding and SD buffer reads, with more responsive cancellation during preparation. The following PAL emulator measurements compare file preparation with version 1.0.1.

| Test file | v1.0.1 | v1.0.2 |
| --- | ---: | ---: |
| 1 track, 4 KB | 11.7 s | 8.9 s |
| 8 aligned tracks, 20 KB | 39.0 s | 24.8 s |
| 8 staggered tracks, 20 KB | 53.9 s | 39.6 s |
| 16 staggered tracks, 20 KB | 61.6 s | 47.7 s |

On the low RAM mapping, up to 12 KiB of prepared timing packets can be buffered in RAM. The high mapping provides a 4 KiB packet cache. For larger files, MIDIPLAY creates unique temporary `MPxxxx` directories at the SD root and reads the prepared segments sequentially. These directories are cleaned up when another file is loaded or the program exits. A hardware reset can leave temporary cache directories behind.

Generated emulator tests used multi-track files with 5,120 MIDI messages. The 32-track test transmitted the messages in approximately 9.91 seconds for a passage expected to last 9.94 seconds, using both ZXpand RAM mappings. The physical ZX81 has also been used to check the WRX introduction and MIDI playback. The 31,250-baud serial link and SD card access set the practical limits for extremely dense MIDI passages.

## Building from source

Requirements: Python 3 and SDCC 4.5 with `sdcc` and `sdasz80` on your PATH.

```sh
python3 build.py
cc -std=c99 -Wall -Wextra -Werror midi.c test_midi.c -o midi_test
./midi_test
```

| File | Purpose |
| --- | --- |
| `MIDIPLAY.P` | Ready-to-load ZX81 program |
| `zx81.c` | Player UI, SD browser, ZXpand I/O and timing cache |
| `midi.c`, `midi.h` | MIDI parsing, validation, track merging and scheduling |
| `start.s` | Z80 startup, SLOW display handling, WRX and low-level routines |
| `intro.zx0`, `intro-bitmap.bin` | Compressed and original introduction artwork |
| `build.py` | Builds the machine code and packages the ZX81 program |
| `prepare_sd.py` | Prepares collections with long file and directory names |
| `test_midi.c` | Host parser and timing regression checks |
| `DEMO.MID` | Original short MIDI test file |

## Credits and references

- [ZXpand+ by Charlie Robson](https://github.com/charlierobson/ZXpand-Vitamins) and its [online manual](https://github.com/charlierobson/ZXpand-Vitamins/wiki/ZXpand---Online-Manual).
- [ZXpand+ MIDI example](https://github.com/charlierobson/ZXpand-Vitamins/tree/master/midi-play).
- WRX high-resolution technique by Wilf Rigter, with timing references from the [z88dk ZX81 library](https://github.com/z88dk/z88dk/blob/master/lib/target/zx81/classic/zx81_hrg.asm).
- The embedded introduction uses the [ZX0](https://github.com/einar-saukas/ZX0) standard Z80 decoder by Einar Saukas and Urusergi.
- Emulator validation using [eighty-three](https://github.com/alffcpu/eighty-three).

## License

MIDIPLAY is released under the [MIT License](LICENSE). The ZX0 decoder in `start.s` is by Einar Saukas and Urusergi and keeps its own [BSD 3-Clause license](ZX0-LICENSE.txt).

The WRX display routine in `start.s` (`wrx_rows` and `wrx_pixels`) is also not covered by the MIT License. It closely follows [`zx81_hrg.asm`](https://github.com/z88dk/z88dk/blob/master/lib/target/zx81/classic/zx81_hrg.asm) from z88dk, which credits Wilf Rigter, Matthias Swatosch and Stefano Bodrato. z88dk is distributed under the [Clarified Artistic License](Z88DK-LICENSE.txt).
