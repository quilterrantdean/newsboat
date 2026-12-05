#!/usr/bin/env python3
"""Print every DLL!symbol a 32-bit PE image imports, one per line.

The Windows XP build links everything statically, so the import table of
newsboat.exe/podboat.exe is the complete list of operating-system surface the
executables depend on.  The allowlist check in the workflow compares this list
against contrib/windows-xp-mingw32/xp-imports.allowlist.txt: a blacklist of
"APIs newer than XP" can only ever catch the names somebody already thought of
(if_nametoindex slipped through exactly that way), while an allowlist makes any
new import a build failure until somebody reviews it.

Output is sorted and de-duplicated, e.g.

    kernel32.dll!CloseHandle
    ws2_32.dll!socket

Symbols imported by ordinal are printed as dll!#nnn.
"""

import struct
import sys


def read_sections(data):
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_offset:pe_offset + 4] != b"PE\0\0":
        raise ValueError("not a PE image")
    section_count = struct.unpack_from("<H", data, pe_offset + 6)[0]
    optional_size = struct.unpack_from("<H", data, pe_offset + 20)[0]
    optional = pe_offset + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    if magic == 0x10B:
        directory_offset = optional + 96
    elif magic == 0x20B:
        directory_offset = optional + 112
    else:
        raise ValueError("unknown optional header magic %#x" % magic)

    import_rva, import_size = struct.unpack_from("<II", data, directory_offset + 8)

    sections = []
    table = optional + optional_size
    for index in range(section_count):
        entry = table + index * 40
        virtual_size, virtual_address = struct.unpack_from("<II", data, entry + 8)
        raw_size, raw_offset = struct.unpack_from("<II", data, entry + 16)
        sections.append((virtual_address, max(virtual_size, raw_size), raw_offset))

    def rva_to_offset(rva):
        for virtual_address, size, raw_offset in sections:
            if virtual_address <= rva < virtual_address + size:
                return rva - virtual_address + raw_offset
        raise ValueError("RVA %#x is not backed by any section" % rva)

    return rva_to_offset, import_rva, import_size


def string_at(data, offset):
    end = data.index(b"\0", offset)
    return data[offset:end].decode("ascii", "replace")


def imports_of(path):
    with open(path, "rb") as handle:
        data = handle.read()

    rva_to_offset, import_rva, _ = read_sections(data)
    if import_rva == 0:
        return set()

    result = set()
    descriptor = rva_to_offset(import_rva)
    while True:
        original_thunk, _, _, name_rva, first_thunk = struct.unpack_from(
            "<IIIII", data, descriptor)
        if original_thunk == 0 and name_rva == 0 and first_thunk == 0:
            break

        dll = string_at(data, rva_to_offset(name_rva)).lower()
        thunk = original_thunk or first_thunk
        cursor = rva_to_offset(thunk)
        while True:
            value = struct.unpack_from("<I", data, cursor)[0]
            if value == 0:
                break
            if value & 0x80000000:
                result.add("%s!#%d" % (dll, value & 0xFFFF))
            else:
                hint_name = rva_to_offset(value & 0x7FFFFFFF)
                result.add("%s!%s" % (dll, string_at(data, hint_name + 2)))
            cursor += 4

        descriptor += 20

    return result


def main(paths):
    symbols = set()
    for path in paths:
        symbols |= imports_of(path)

    if not symbols:
        print("no imports found in %s" % ", ".join(paths), file=sys.stderr)
        return 1

    for symbol in sorted(symbols):
        print(symbol)
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("usage: %s IMAGE..." % sys.argv[0], file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1:]))
