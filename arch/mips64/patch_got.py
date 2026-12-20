#!/usr/bin/env python3
"""Retarget reserved REL32 entries at the loader's own GOT slots.

MIPS linkers resolve GOT slots for local symbols to link-time values and emit
no dynamic relocations for them, which makes a position-independent
interpreter unusable: the first GOT dereference goes to an unbased address.
got_reloc_slots.S reserves one R_MIPS_REL32 entry per slot in .data.rel.ro;
this script rewrites those entries to point at the local GOT slots that need
the load bias, so the loader can apply DT_REL at startup.

The predicate follows the MIPS ABI rather than matching symbol values: every
local GOT entry ([0, DT_MIPS_LOCAL_GOTNO)) is an address into the
interpreter, so a slot is retargeted iff it has no REL32 entry yet and its
value lies inside one of the interpreter's PT_LOAD virtual ranges.  Values
outside those ranges are reserved slots or sentinels (e.g. 0x80000000) and
are never retargeted; a zero stays zero.  Any value inside a PT_LOAD range
is far below the architecture's user address limit by construction.

Run as a post-link step on the interpreter; it edits the ELF in place.
The interpreter must NOT be stripped before this step: the reserved entries
are located through __mips64_got_reloc_slots in .symtab.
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
        dynamic = elf.get_section_by_name(".dynamic")

        if got is None or rel is None or symtab is None:
            fail("missing .got/.rel.dyn/.symtab (do not strip the interpreter)")

        loaded = [
            (segment["p_vaddr"], segment["p_vaddr"] + segment["p_memsz"])
            for segment in elf.iter_segments()
            if segment["p_type"] == "PT_LOAD"
        ]

        local_gotno = 0

        if dynamic is not None:
            for tag in dynamic.iter_tags():
                if tag.entry.d_tag == "DT_MIPS_LOCAL_GOTNO":
                    local_gotno = int(tag.entry.d_val)

        slots_value = None
        slots_size = 0

        for symbol in symtab.iter_symbols():
            if symbol.name == "__mips64_got_reloc_slots":
                slots_value = symbol["st_value"]
                slots_size = symbol["st_size"]

        if slots_value is None or slots_size == 0:
            fail("__mips64_got_reloc_slots not found (got_reloc_slots.S missing?)")

        got_data = got.data()
        got_addr = got["sh_addr"]

        rel_data = bytearray(rel.data())
        rel_offset = rel["sh_offset"]

        covered = {
            int.from_bytes(rel_data[offset : offset + 8], "big")
            for offset in range(0, len(rel_data), 16)
        }

        reserved = [
            offset
            for offset in range(0, len(rel_data), 16)
            if slots_value
            <= int.from_bytes(rel_data[offset : offset + 8], "big")
            < slots_value + slots_size
        ]

        limit = min(len(got_data), local_gotno * 8) if local_gotno else len(got_data)
        targets = []

        for offset in range(0, limit - 7, 8):
            slot = got_addr + offset

            if slot in covered:
                continue

            value = int.from_bytes(got_data[offset : offset + 8], "big")

            if value != 0 and any(low <= value < high for low, high in loaded):
                targets.append(slot)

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
