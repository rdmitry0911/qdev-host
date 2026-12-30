# SPDX-License-Identifier: GPL-2.0-or-later
"""Made-up kexts whose Mach-O carries a build table, for the off-guest tests: only what uniq-vgpu-mkbundle and the
installer read (load commands, sections, symbols, the table and its texts). The layouts are those of the real binaries:
apple-virgl include/avgl/avgl_os_abi_registry.h (avgl_osabi_build) and guest-plugins/PVGPluginFix/pvgc/pvgc_page.h
(pvgc_build; its size depends on the version, here ROW). They are no evidence for the real ones."""
import os, struct

DRIVER, PLUGIN, VIDEO = "__ZL17avgl_osabi_builds", "__ZL11pvgc_builds", "_avgl_osabi_builds"
MAIN = [("25C56", 1), ("25E253", 1), ("25G342", 1), ("25G450", 1)]     # the driver's table on main, 2026-12-30
ROW = 120
TEXT, DATA = 0x1000, 0x9000                                            # address = offset in the file


def macho(uuid, symbol=None, table=None, symbols=True):
    """table(text) -> bytes; text(s) puts a text into the file and returns its address"""
    texts = bytearray()

    def text(s):
        texts.extend(s.encode() + b"\0")
        return TEXT + len(texts) - len(s) - 1
    raw = table(text) if table else b""
    end = DATA + len(raw)
    end += -end % 16
    names = b"\0" + (symbol or "_none").encode() + b"\0_next\0"
    syms = struct.pack("<IBBHQ", 1, 0x0e, 2, 0, DATA) + struct.pack("<IBBHQ", len(names) - 6, 0x0e, 2, 0, end) if symbols else b""

    def segment(name, sect, addr, size):
        return (struct.pack("<II16sQQQQIIII", 0x19, 152, name, addr, size, addr, size, 7, 7, 1, 0)
                + struct.pack("<16s16sQQIIIIIIII", sect, name, addr, size, addr, 4, 0, 0, 0, 0, 0, 0))
    symoff = DATA + 0x4000
    cmds = [segment(b"__TEXT", b"__cstring", TEXT, 0x8000), segment(b"__DATA", b"__const", DATA, 0x4000),
            struct.pack("<IIIIII", 0x2, 24, symoff, len(syms) // 16, symoff + len(syms), len(names)),
            struct.pack("<II", 0x1b, 24) + bytes.fromhex(uuid.replace("-", ""))]
    head = struct.pack("<IIIIIIII", 0xfeedfacf, 0x01000007, 3, 0xb, len(cmds), sum(map(len, cmds)), 0, 0) + b"".join(cmds)
    out = bytearray(symoff)
    out[:len(head)] = head
    out[TEXT:TEXT + len(texts)] = texts
    out[DATA:DATA + len(raw)] = raw
    return bytes(out) + syms + names


def driver(uuid, rows=MAIN, symbol=DRIVER, change=lambda raw: raw, **kw):
    return macho(uuid, symbol, lambda text: change(b"".join(
        struct.pack("<QIIIIIIQ", text(b), 25, i, 1 << i, 0, on, 0, text("where it was read")) for i, (b, on) in enumerate(rows))), **kw)


def plugin(uuid, builds, symbol=PLUGIN, change=lambda raw: raw, **kw):
    return macho(uuid, symbol, lambda text: change(b"".join(
        struct.pack("<QQQ", text(b), text("429FA8C4-7FDA-3357-9681-A276EFA2B2C6"), text("ab" * 32)).ljust(ROW, b"\7") for b in builds)), **kw)


def kext(where, name, ident, binary):
    """a .kext directory with this executable; returns its path"""
    top = os.path.join(where, name + ".kext")
    os.makedirs(os.path.join(top, "Contents", "MacOS"), exist_ok=True)
    with open(os.path.join(top, "Contents", "Info.plist"), "w") as f:
        f.write("<plist><dict>\n<key>CFBundleIdentifier</key><string>%s</string>\n"
                "<key>CFBundleExecutable</key><string>%s</string>\n</dict></plist>\n" % (ident, name))
    path = os.path.join(top, "Contents", "MacOS", name)
    with open(path, "wb") as f:
        f.write(binary)
    os.chmod(path, 0o755)
    return top
