"""Reconstruct known VU variants from a verified local disc.

The catalog contains disc offsets, VU addresses, lengths and hashes, without
instruction data. The runtime independently checks all reachable words
against live microcode before selecting any prepared variant.
"""
import hashlib
import json
import struct
from pathlib import Path


def prepare(iso_path, catalog_path, output, report):
    catalog = json.loads(Path(catalog_path).read_text(encoding="ascii"))
    if catalog["format"] != 1:
        raise ValueError("Unsupported VU catalog format")
    programs = catalog["programs"]
    ready = [0, 0]
    with open(iso_path, "rb") as disc:
        disc_size = disc.seek(0, 2)
        for index, program in enumerate(programs, 1):
            unit = program["unit"]
            if unit not in (0, 1):
                raise ValueError("Invalid VU unit")
            slots = (512, 2048)[unit]
            entry = program["entry"]
            if not 0 <= entry < slots:
                raise ValueError("Invalid VU entry point")
            image = bytearray(slots * 8)
            used = set()
            compatible = disc_size == catalog["isoSize"]
            for address, offset, count in program["reads"]:
                addresses = range(address, address + count)
                if (count <= 0 or address < 0 or address + count > slots
                        or offset < 0 or offset + count * 8 > catalog["isoSize"]
                        or used.intersection(addresses)):
                    raise ValueError("Invalid or overlapping VU catalog range")
                used.update(addresses)
                if compatible:
                    disc.seek(offset)
                    data = disc.read(count * 8)
                    if len(data) != count * 8:
                        compatible = False
                    else:
                        image[address * 8:(address + count) * 8] = data
            digest = hashlib.sha256(image).hexdigest()
            if compatible and digest == program["sha256"]:
                target = Path(output, f"vu{unit}_{entry:04x}_{digest}.bin")
                target.write_bytes(struct.pack("<I", entry) + image)
                ready[unit] += 1
            report(index, len(programs))
    return ready
