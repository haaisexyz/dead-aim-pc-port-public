#!/usr/bin/env python3
"""Copies the game executable (SLUS_206.69) out of the user's own disc image.

Only this one file is read from the ISO; nothing else is extracted. The copy is checked
against the known SHA-1 of the retail USA release, so the rest of the build always works
on the same code.

Usage: python tools/get_elf.py <disc.iso> <output file>
"""
import hashlib
import struct
import sys

NAME = "SLUS_206.69"
SHA1 = "8afca58d8016928f2469a5b32073a30fb3307a4d"   # Resident Evil: Dead Aim (USA), SLUS-20669


def sector(f, lba):
    f.seek(lba * 2048)
    return f.read(2048)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    iso, out = sys.argv[1], sys.argv[2]
    with open(iso, "rb") as f:
        pvd = sector(f, 16)
        if pvd[0] != 1 or pvd[1:6] != b"CD001":
            sys.exit("error: not an ISO 9660 image: " + iso)
        root_lba, root_len = struct.unpack_from("<I", pvd, 158)[0], struct.unpack_from("<I", pvd, 166)[0]
        for s in range((root_len + 2047) // 2048):
            d = sector(f, root_lba + s)
            p = 0
            while p < 2048 and d[p]:
                ln = d[p]
                name = d[p + 33:p + 33 + d[p + 32]].decode("ascii", "replace").split(";")[0]
                if name.upper() == NAME:
                    lba, size = struct.unpack_from("<I", d, p + 2)[0], struct.unpack_from("<I", d, p + 10)[0]
                    f.seek(lba * 2048)
                    data = f.read(size)
                    digest = hashlib.sha1(data).hexdigest()
                    if digest != SHA1:
                        sys.exit("error: %s has SHA-1 %s, expected %s (only the USA release SLUS-20669 is supported)" % (NAME, digest, SHA1))
                    with open(out, "wb") as o:
                        o.write(data)
                    print("OK: %s copied from your disc (SHA-1 verified)" % NAME)
                    return
                p += ln
    sys.exit("error: %s not found on this disc. Is this Resident Evil: Dead Aim (USA)?" % NAME)


if __name__ == "__main__":
    main()
