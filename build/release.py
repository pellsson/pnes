#!/usr/bin/env python3
"""Puts a release together: pnes-win64-v<version>.zip, in the repository root.

    python build/release.py <version>        (release-windows.bat builds first, then runs this)

A plain zip with one directory in it, laid out as the repository is, because that is where the programs look for
each other: pnes-studio for its fonts and for what it hands the agent, mcp/server.py for bin/pnes-tas. In it:

    bin/            pnes.exe, pnes-studio.exe, pnes-tas.exe
    mcp/server.py   the MCP server the agent talks to (Python 3, which the user installs)
    .no-agent-access/   the instructions, skills and MCP descriptor pnes-studio installs for the agent
    studio/assets/  the fonts and the logo
    README.md, LICENSE (when the repository has one), licenses/ (what is linked in or shipped along)

Not in it: ROMs, movies, save states, labels, sessions. Only what is named here gets in, and of the directories
only what git tracks.
"""
import os
import struct
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINARIES = ("pnes.exe", "pnes-studio.exe", "pnes-tas.exe")
FILES = ("README.md", "mcp/server.py")
OPTIONAL = ("LICENSE", "LICENSE.md", "LICENSE.txt")  # the project's own, when there is one
TREES = (".no-agent-access", "studio/assets")
LICENSES = (("thirdparty/raylib/LICENSE", "licenses/raylib-LICENSE.txt"),
            ("studio/assets/DejaVu-LICENSE.txt", "licenses/DejaVu-LICENSE.txt"),
            ("libpnes/pheap/LICENSE", "licenses/pheap-LICENSE.txt"))
# What a program linked with /MT does not ask for: the VC++ redistributable and the universal CRT.
CRT_DLLS = ("vcruntime", "msvcp", "msvcr", "ucrtbase", "api-ms-win-crt", "concrt", "vcomp")
NEVER = (".nes", ".fm2", ".bk2", ".pnessave", ".zip")


def fail(text):
    sys.exit("release: " + text)


def imports(path):
    """The DLLs a PE file says it needs."""
    with open(path, "rb") as f:
        data = f.read()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0":
        fail("%s is not a program" % path)
    count, opt_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != 0x20B:
        fail("%s is not a 64-bit program" % path)
    import_rva = struct.unpack_from("<I", data, opt + 112 + 8)[0]  # the second data directory
    sections = [struct.unpack_from("<IIII", data, opt + opt_size + i * 40 + 8) for i in range(count)]  # size, rva, raw size, raw

    def at(rva):
        for size, start, raw_size, raw in sections:
            if start <= rva < start + max(size, raw_size):
                return raw + rva - start
        fail("%s: nothing is at %X" % (path, rva))

    names = []
    pos = at(import_rva) if import_rva else None
    while pos is not None:
        name_rva = struct.unpack_from("<I", data, pos + 12)[0]
        if not name_rva:
            break
        start = at(name_rva)
        names.append(data[start:data.index(b"\0", start)].decode("ascii").lower())
        pos += 20
    return names


def tracked(tree):
    """What git has of a directory: a build leaves other things lying about."""
    try:
        out = subprocess.run(["git", "ls-files", "-z", "--", tree], cwd=ROOT, check=True, stdout=subprocess.PIPE).stdout
        found = [p for p in out.decode("utf-8").split("\0") if p]
    except (OSError, subprocess.CalledProcessError):
        found = []
    if not found:  # not a checkout: an archive of the source
        for where, _, names in os.walk(os.path.join(ROOT, tree)):
            found += [os.path.relpath(os.path.join(where, n), ROOT).replace("\\", "/") for n in names]
    return sorted(found)


def main(argv):
    if len(argv) != 2 or not argv[1].strip() or any(c in argv[1] for c in '/\\:*?"<>| '):
        fail("usage: python build/release.py <version>, as in 1.0 for pnes-win64-v1.0.zip")
    version = argv[1][1:] if argv[1].lower().startswith("v") else argv[1]
    name = "pnes-win64-v%s" % version

    content = []  # (the file, what it is called in the zip)
    for exe in BINARIES:
        path = os.path.join(ROOT, "bin", exe)
        if not os.path.exists(path):
            fail("bin/%s is missing: build first (release-windows.bat does both)" % exe)
        needs = [d for d in imports(path) if d.startswith(CRT_DLLS)]
        if needs:
            fail("bin/%s needs %s: it was not linked with the static CRT (/MT)" % (exe, ", ".join(needs)))
        content.append((path, "bin/" + exe))
    for rel in FILES:
        content.append((os.path.join(ROOT, rel), rel))
    for tree in TREES:
        found = tracked(tree)
        if not found:
            fail("%s has nothing in it" % tree)
        content += [(os.path.join(ROOT, rel), rel) for rel in found]
    own = [rel for rel in OPTIONAL if os.path.exists(os.path.join(ROOT, rel))]
    content += [(os.path.join(ROOT, rel), rel) for rel in own]
    content += [(os.path.join(ROOT, src), dst) for src, dst in LICENSES if os.path.exists(os.path.join(ROOT, src))]

    for path, rel in content:
        if not os.path.isfile(path):
            fail("%s is missing" % rel)
        if rel.lower().endswith(NEVER):
            fail("%s does not belong in a release" % rel)

    out = os.path.join(ROOT, name + ".zip")
    with zipfile.ZipFile(out + ".tmp", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path, rel in sorted(content, key=lambda c: c[1]):
            z.write(path, "%s/%s" % (name, rel))
    os.replace(out + ".tmp", out)

    print("%s: %d files, %.1f MB" % (os.path.basename(out), len(content), os.path.getsize(out) / 1e6))
    for _, rel in sorted(content, key=lambda c: c[1]):
        print("  " + rel)
    if not own:
        print("release: note: the repository has no LICENSE file, so the zip has none of the project's own")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
