#!/usr/bin/env python3
"""Post-process a mingw-linked kernel PE so it looks like an NT/Win98 driver.

  pefix.py IMAGE [--only-import DLL ...]

- clears IMAGE_FILE_DLL from the file header (mingw -shared sets it; -shared is
  used only to get a .reloc section, which Win98's PE loader needs)
- clears DllCharacteristics (DYNAMIC_BASE/NX/... mean nothing to Win98)
- checks a .reloc directory is present
- with --only-import: fails if the image imports from any other DLL
- upper-cases imported DLL names
- recomputes the PE checksum
"""
import struct
import sys


def checksum(data, csum_off):
    total = 0
    n = len(data)
    padded = data + (b"\0" if n % 2 else b"")
    for i in range(0, len(padded), 2):
        if i == csum_off or i == csum_off + 2:
            continue
        total += padded[i] | (padded[i + 1] << 8)
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + n) & 0xFFFFFFFF


def rva_to_off(sections, rva):
    for va, vsize, raw, rawsize in sections:
        if va <= rva < va + max(vsize, rawsize):
            return rva - va + raw
    raise ValueError("RVA %#x not in any section" % rva)


def cstr(data, off):
    end = data.index(b"\0", off)
    return data[off:end].decode("ascii")


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    path = args[0]
    allowed = None
    if "--only-import" in args:
        allowed = {a.upper() for a in args[args.index("--only-import") + 1:]}

    data = bytearray(open(path, "rb").read())
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        sys.exit("not a PE image")
    fh = pe + 4
    nsect, = struct.unpack_from("<H", data, fh + 2)
    opt_size, = struct.unpack_from("<H", data, fh + 16)
    chars, = struct.unpack_from("<H", data, fh + 18)
    opt = fh + 20
    if struct.unpack_from("<H", data, opt)[0] != 0x10B:
        sys.exit("not PE32")

    struct.pack_into("<H", data, fh + 18, chars & ~0x2000)       # IMAGE_FILE_DLL
    struct.pack_into("<H", data, opt + 70, 0)                     # DllCharacteristics

    ndirs, = struct.unpack_from("<I", data, opt + 92)
    dirs = [struct.unpack_from("<II", data, opt + 96 + 8 * i) for i in range(ndirs)]
    sect = opt + opt_size
    sections = []
    for i in range(nsect):
        s = sect + 40 * i
        vsize, va, rawsize, raw = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, vsize, raw, rawsize))

    if ndirs <= 5 or dirs[5][1] == 0:
        sys.exit("no base relocations: Win98 cannot load this image")

    imports = []
    if dirs[1][1]:
        off = rva_to_off(sections, dirs[1][0])
        while True:
            name_rva = struct.unpack_from("<I", data, off + 12)[0]
            if name_rva == 0:
                break
            noff = rva_to_off(sections, name_rva)
            name = cstr(data, noff)
            # MS-built drivers import "SCSIPORT.SYS"/"NTOSKRNL.EXE" in upper case;
            # match that rather than rely on the Win98 loader comparing nocase
            data[noff:noff + len(name)] = name.upper().encode("ascii")
            imports.append(name.upper())
            off += 20
    if allowed is not None:
        bad = [d for d in imports if d.upper() not in allowed]
        if bad:
            sys.exit("unexpected imports from: " + ", ".join(bad))

    csum_off = opt + 64
    struct.pack_into("<I", data, csum_off, 0)
    struct.pack_into("<I", data, csum_off, checksum(bytes(data), csum_off))
    open(path, "wb").write(data)
    print("%s: imports %s, %d bytes" % (path, ", ".join(imports) or "nothing", len(data)))


if __name__ == "__main__":
    main()
