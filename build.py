"""Link the Z80 player and wrap it as a ZX81 BASIC program."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile

ENTRY = 0x4082
DATA = 0x8000
RAM_LIMIT = 0x9C00  # Keep the top 1 KiB of the common ZXpand bank free.
PROGRAM_LIMIT = 0x7E40  # Leave at least 448 bytes for the BASIC load stack.


def basic_line(number, text):
    return struct.pack(">H", number) + struct.pack("<H", len(text) + 1) + text + b"\x76"


def program(code):
    # Line zero holds machine code. ROM LOAD starts at line 10 (SLOW).
    rem = basic_line(0, b"\xea" + code)
    slow = basic_line(10, b"\xe4")
    digits = bytes(0x1C + int(digit) for digit in str(ENTRY))
    run = basic_line(20, b"\xf9\xd4\xc5\x0b" + digits + b"\x0b")
    display_address = 0x407D + len(rem + slow + run)
    # Blank leading character row, 18 expanded UI rows, five BASIC rows.
    variables = display_address + 2 + 18 * 33 + 5
    end = variables + 1
    if end > PROGRAM_LIMIT:
        raise ValueError(f"Program and display end at {end:#06x}, above {PROGRAM_LIMIT:#06x}")
    system = bytearray(0x407D - 0x4009)
    words = {
        0x400C: display_address,
        0x400E: display_address + 1,
        0x4010: variables,
        0x4014: end,
        0x4016: end - 1,
        0x401A: end,
        0x401C: end,
        0x401F: 0x405D,
        0x4023: 1,
        0x4029: 0x407D + len(rem),
        0x4030: 0x0C8D,
        0x4034: 0xFFFF,
    }
    for address, value in words.items():
        struct.pack_into("<H", system, address - 0x4009, value)
    for address, value in {
        0x4022: 2, 0x4025: 255, 0x4026: 255, 0x4027: 255,
        0x4028: 55, 0x4038: 0xBC, 0x4039: 33, 0x403A: 24, 0x403B: 0x40,
    }.items():
        system[address - 0x4009] = value
    display = b"\x76\x76" + (bytes(32) + b"\x76") * 18 + b"\x76" * 5
    return bytes(system) + rem + slow + run + display + b"\x80"


def read_hex(path):
    memory = {}
    for line in path.read_text().splitlines():
        record = bytes.fromhex(line[1:])
        if line[0] != ":" or len(record) != record[0] + 5 or sum(record) & 255:
            raise ValueError("Invalid Intel HEX")
        count, hi, lo, record_type = record[:4]
        if record_type == 1:
            break
        if record_type != 0:
            raise ValueError("Unexpected Intel HEX record type")
        address = hi * 256 + lo
        for offset, byte in enumerate(record[4:4 + count]):
            memory[address + offset] = byte
    if min(memory) != ENTRY or max(memory) >= PROGRAM_LIMIT:
        raise ValueError(f"Linked code range {min(memory):#06x}..{max(memory):#06x} outside program range")
    return bytes(memory.get(address, 0) for address in range(ENTRY, max(memory) + 1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdcc", default="sdcc")
    parser.add_argument("--assembler", default="sdasz80")
    parser.add_argument("--output", type=Path, default=Path(__file__).with_name("MIDIPLAY.P"))
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="zx81-midi-") as directory:
        def run(*cmd):
            subprocess.run(cmd, check=True, cwd=directory)

        run(args.assembler, "-o", "start.rel", str(source / "start.s"))
        options = ("-mz80", "--std-sdcc11", "--opt-code-size", "--fomit-frame-pointer", "--max-allocs-per-node", "150000")
        for stem in ("midi", "zx81"):
            run(args.sdcc, *options, "-S", str(source / (stem + ".c")), "-o", stem + ".asm")
            assembly = (Path(directory) / (stem + ".asm")).read_text()
            instructions = "\n".join(line.split(";", 1)[0] for line in assembly.splitlines())
            if re.search(r"\bix[hl]?\b|\bex\s+af\s*,", instructions, re.I):
                raise ValueError(f"{stem} clobbers a register reserved for SLOW video")
            run(args.assembler, "-o", stem + ".rel", stem + ".asm")
        packed = (source / "intro.zx0").read_bytes()
        intro_asm = [".module intro", ".globl _intro_packed", ".area _CODE", "_intro_packed:"]
        for offset in range(0, len(packed), 16):
            intro_asm.append("    .db " + ",".join(f"0x{byte:02x}" for byte in packed[offset:offset + 16]))
        (Path(directory) / "intro.asm").write_text("\n".join(intro_asm) + "\n")
        run(args.assembler, "-o", "intro.rel", "intro.asm")
        run(args.sdcc, *options, "--no-std-crt0", "--nostdlib", "--code-loc", hex(ENTRY),
            "--data-loc", hex(DATA), "start.rel", "zx81.rel", "midi.rel", "intro.rel", "-o", "player.ihx")
        link_map = (Path(directory) / "player.map").read_text()
        for section in ("DATA", "INITIALIZED", "BSEG", "BSS", "HEAP"):
            match = re.search(rf"^_{section}\s+([0-9A-F]+)\s+([0-9A-F]+)", link_map, re.M)
            if match:
                address, length = (int(value, 16) for value in match.groups())
                if length and (address < DATA or address + length > RAM_LIMIT):
                    raise ValueError("Writable section outside RAM allocation")
        code = read_hex(Path(directory) / "player.ihx")
        args.output.write_bytes(program(code))
    print(f"{args.output} ({args.output.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
