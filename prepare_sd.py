"""Copy a MIDI collection to a ZXpand-compatible directory with long titles."""
import argparse
from pathlib import Path
import re
import shutil
import unicodedata

ALIAS_BYTES = 16
TITLE_BYTES = 32
INDEX_NAME = "MIDINAME.BIN"
MAX_RECORDS = 65535 // (ALIAS_BYTES + TITLE_BYTES)
SHORT_NAME = re.compile(r"[A-Z0-9-]{1,8}(?:\.[A-Z0-9-]{1,3})?")
ZX_PUNCTUATION = {
    " ": 0x40, ".": 0x1B, "-": 0x16, "+": 0x15, "/": 0x18,
    ":": 0x0E, "(": 0x10, ")": 0x11, "<": 0x13, ">": 0x12,
    "$": 0x0D, "?": 0x0F, "!": 0x0F, ",": 0x1A,
}


def encode(text):
    """Use ZX81 glyphs and retain spaces without inserting zero terminators."""
    text = unicodedata.normalize("NFKD", text.upper())
    output = bytearray()
    for char in text:
        if unicodedata.combining(char):
            continue
        if "A" <= char <= "Z":
            output.append(ord(char) - ord("A") + 0x26)
        elif "0" <= char <= "9":
            output.append(ord(char) - ord("0") + 0x1C)
        else:
            output.append(ZX_PUNCTUATION.get(char, 0x40))
    return bytes(output)


def entry_record(alias, title, directory):
    if directory:
        alias = f"<{alias}>"
        title = f"<{title}>"
    alias_bytes = encode(alias)
    title_bytes = encode(title)
    if len(title_bytes) > 30:
        # Keep the directory marker or MIDI extension visible when truncated.
        suffix = encode("...>" if directory else "...MID")
        title_bytes = title_bytes[:30 - len(suffix)] + suffix
    return alias_bytes.ljust(ALIAS_BYTES, b"\0") + title_bytes.ljust(TITLE_BYTES, b"\0")


def prepare(source, destination):
    entries = [
        item for item in source.iterdir()
        if not item.is_symlink() and
        (item.is_dir() or (item.is_file() and item.suffix.lower() == ".mid"))
        and not item.name.startswith(".")
    ]
    entries.sort(key=lambda item: (not item.is_dir(), item.name.casefold(), item.name))
    if len(entries) > MAX_RECORDS:
        raise ValueError(f"{source} has more than {MAX_RECORDS} entries")
    reserved = {INDEX_NAME}
    for item in entries:
        upper = item.name.upper()
        if SHORT_NAME.fullmatch(upper):
            reserved.add(upper)
    used = {INDEX_NAME}
    records = bytearray()
    number = 0

    for item in entries:
        directory = item.is_dir()
        alias = item.name.upper()
        if not SHORT_NAME.fullmatch(alias) or alias in used:
            while True:
                number += 1
                alias = f"{'D' if directory else 'M'}{number:07d}"
                if not directory:
                    alias += ".MID"
                if alias not in reserved and alias not in used:
                    break
        used.add(alias)
        target = destination / alias
        if directory:
            target.mkdir()
            prepare(item, target)
        else:
            with item.open("rb") as src, target.open("xb") as dst:
                shutil.copyfileobj(src, dst)
        records.extend(entry_record(alias, item.name, directory))

    with (destination / INDEX_NAME).open("xb") as index:
        index.write(records)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="directory with the original MIDI collection")
    parser.add_argument("destination", type=Path, help="new directory for the SD-ready copy")
    args = parser.parse_args()
    source = args.source.resolve()
    destination = args.destination.resolve()
    if not source.is_dir():
        parser.error("source must be a directory")
    if destination == source or source in destination.parents:
        parser.error("destination must be outside the source directory")
    try:
        destination.mkdir()
        prepare(source, destination)
    except (OSError, ValueError) as error:
        parser.exit(1, f"Preparation failed: {error}\n")
    print(f"SD collection prepared in {destination}")


if __name__ == "__main__":
    main()
