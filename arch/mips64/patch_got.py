#!/usr/bin/env python3
"""Retarget reserved REL32 entries at the loader's own GOT slots.

MIPS linkers resolve GOT slots for local symbols to link-time values and emit
no dynamic relocations for them, which makes a position-independent
interpreter unusable: the first GOT dereference goes to an unbased address.
got_reloc_slots.S reserves one R_MIPS_REL32 entry per slot in .data.rel.ro;
this script rewrites those entries to point at every GOT slot whose value is
the address of a defined symbol -- exactly the slots that need the load bias
added -- so start.S can apply DT_REL before entering ld_main.  Leftover
reserved entries become R_MIPS_NONE and are ignored.

Run as a post-link step on the interpreter; it edits the ELF in place.
The interpreter must NOT be stripped before this step: the GOT slots that
need the load bias are identified by matching their values against defined
symbol addresses from .symtab.
"""

import sys

from elftools.elf.elffile import ELFFile


def fail(message):
    sys.exit(f"patch_got: {message}")


def main(argv):
    if len(argv) != 2:
        fail("usage: patch_got.py <interpreter.so>")

    path = argv[1]

    with open(path, "r+b") as stream:
        elf = ELFFile(stream)

        got = elf.get_section_by_name(".got")
        rel = elf.get_section_by_name(".rel.dyn")
        symtab = elf.get_section_by_name(".symtab")

        if got is None or rel is None or symtab is None:
            fail("missing .got/.rel.dyn/.symtab (do not strip the interpreter)")

        addresses = set()
        slots_value = None
        slots_size = 0

        for symbol in symtab.iter_symbols():
            if symbol["st_shndx"] == "SHN_UNDEF":
                continue

            if symbol.name == "__mips64_got_reloc_slots":
                slots_value = symbol["st_value"]
                slots_size = symbol["st_size"]
            elif symbol["st_value"] != 0:
                addresses.add(symbol["st_value"])

        if slots_value is None or slots_size == 0:
            fail("__mips64_got_reloc_slots not found (got_reloc_slots.S missing?)")

        got_data = got.data()
        got_addr = got["sh_addr"]

        targets = []

        for offset in range(0, len(got_data) - 7, 8):
            value = int.from_bytes(got_data[offset : offset + 8], "big")

            if value != 0 and value in addresses:
                targets.append(got_addr + offset)

        rel_data = bytearray(rel.data())
        rel_offset = rel["sh_offset"]

        reserved = [
            offset
            for offset in range(0, len(rel_data), 16)
            if slots_value
            <= int.from_bytes(rel_data[offset : offset + 8], "big")
            < slots_value + slots_size
        ]

        if len(targets) > len(reserved):
            fail(f"{len(targets)} GOT slots need a bias but only {len(reserved)} "
                 "reserved entries exist; raise the count in got_reloc_slots.S")

        for index, entry in enumerate(reserved):
            if index < len(targets):
                rel_data[entry : entry + 8] = targets[index].to_bytes(8, "big")
                rel_data[entry + 8 : entry + 16] = (3).to_bytes(8, "big")
            else:
                rel_data[entry + 8 : entry + 16] = (0).to_bytes(8, "big")

        stream.seek(rel_offset)
        stream.write(rel_data)

    print(f"patch_got: redirected {len(targets)} REL32 entries at GOT slots")


if __name__ == "__main__":
    main(sys.argv)
