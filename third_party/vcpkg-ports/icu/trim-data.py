# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

import re
import struct
import sys

KEPT = re.compile(r"coll/(ucadata\.icu|res_index\.res|root\.res|zh(_\w+)?\.res)$")
ALIGNMENT = 16


def padded(data):
    return data + b"\xaa" * (-len(data) % ALIGNMENT)


def entries_of(archive):
    start = struct.unpack_from("<H", archive)[0]
    count = struct.unpack_from("<I", archive, start)[0]
    table = [struct.unpack_from("<II", archive, start + 4 + 8 * i) for i in range(count)]
    ends = [offset for _, offset in table[1:]] + [len(archive) - start]
    entries = []
    for (name_at, data_at), end in zip(table, ends):
        name_start = start + name_at
        name = archive[name_start : archive.index(b"\0", name_start)]
        entries.append((name, archive[start + data_at : start + end]))
    return archive[:start], entries


def packed(header, entries):
    names = b""
    name_offsets = []
    first_name = 4 + 8 * len(entries)
    for name, _ in entries:
        name_offsets.append(first_name + len(names))
        names += name + b"\0"
    contents_at = len(header) + first_name + len(names)
    names += b"\xaa" * (-contents_at % ALIGNMENT)
    offset = first_name + len(names)
    table = struct.pack("<I", len(entries))
    contents = b""
    for name_offset, (_, data) in zip(name_offsets, entries):
        table += struct.pack("<II", name_offset, offset + len(contents))
        contents += padded(data)
    return header + table + names + contents


path = sys.argv[1]
with open(path, "rb") as file:
    header, entries = entries_of(file.read())
kept = [entry for entry in entries if KEPT.search(entry[0].decode("ascii"))]
if not any(name.endswith(b"coll/zh.res") for name, _ in kept):
    sys.exit("the ICU data holds no Chinese collation")
with open(path, "wb") as file:
    file.write(packed(header, kept))
