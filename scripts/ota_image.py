"""
ota_image.py - turn the STM32 app's firmware.bin into a signed-format OTA
image (OTA_PLAN.md §4), and write firmware.ota for OTA delivery.

The image is MCUboot's format, byte for byte what `imgtool sign --header-size
0x200 --pad-header --align 4` writes without a key (a SHA-256 TLV, no
signature yet). It is written here rather than by imgtool so a build needs no
extra Python package; tools/test_ota_image_py.py checks the bytes against
imgtool. The bootloader and the app parse it with lib/ota_common/ota_image.c.

    0x000  header (32 B: magic, load addr 0, header size, protected TLV size,
           image size, flags, version major.minor.revision+build), 0xFF to 0x200
    0x200  firmware.bin, vector table first
           protected TLVs: 0xA0 board id (1 B), 0xA1 git hash (4 B)
           unprotected TLVs: 0x10 SHA-256 of everything above

As a PlatformIO post script (an env sets custom_ota_board_id), it replaces
firmware.bin with the image after every link, so `pio run -t upload` and OTA
ship the same bytes. Standalone:

    python3 scripts/ota_image.py in.bin out.bin --version 0.18.0+1150 \\
        --board 0x01 --git 6fb1a661
"""

import hashlib
import struct
import sys
import zlib

IMAGE_MAGIC = 0x96F3B83D
HEADER_SIZE = 0x200
TLV_INFO_MAGIC = 0x6907
TLV_PROT_INFO_MAGIC = 0x6908
TLV_SHA256 = 0x10
TLV_BOARD_ID = 0xA0
TLV_GIT_HASH = 0xA1
SLOT_SIZE = 0xE0000          # 896 KB app slot (ota_layout.h OTA_SLOT_SIZE)

# firmware.ota manifest (OTA_PLAN.md §4): checked at BEGIN, not stored.
MANIFEST_MAGIC = b"POTA"
MANIFEST_VERSION = 1
MANIFEST_SIZE = 64


def parse_version(text):
    """'1.2.3+45' -> (1, 2, 3, 45)."""
    main, _, build = text.partition("+")
    parts = [int(p) for p in main.split(".")]
    while len(parts) < 3:
        parts.append(0)
    return parts[0], parts[1], parts[2], int(build or 0)


def _tlv(kind, value):
    return struct.pack("<HH", kind, len(value)) + value


def sign(payload, version, board_id, git_hash):
    """Return the image bytes for `payload` (firmware.bin)."""
    major, minor, rev, build = version
    prot_body = _tlv(TLV_BOARD_ID, bytes([board_id])) + _tlv(TLV_GIT_HASH, git_hash)
    prot = struct.pack("<HH", TLV_PROT_INFO_MAGIC, 4 + len(prot_body)) + prot_body
    header = struct.pack("<IIHHII BBHI I", IMAGE_MAGIC, 0, HEADER_SIZE, len(prot),
                         len(payload), 0, major, minor, rev, build, 0)
    assert len(header) == 32
    body = header + b"\xff" * (HEADER_SIZE - len(header)) + bytes(payload) + prot
    digest = hashlib.sha256(body).digest()
    unprot_body = _tlv(TLV_SHA256, digest)
    image = body + struct.pack("<HH", TLV_INFO_MAGIC, 4 + len(unprot_body)) + unprot_body
    if len(image) > SLOT_SIZE:
        raise ValueError("image is %d bytes, the slot holds %d" % (len(image), SLOT_SIZE))
    return image


def manifest(image, version, board_id, min_bootloader=1):
    """The 64-byte firmware.ota manifest for `image`."""
    major, minor, rev, build = version
    m = MANIFEST_MAGIC + struct.pack("<BBBBI", MANIFEST_VERSION, board_id, 0, 0, len(image))
    m += hashlib.sha256(image).digest()
    m += struct.pack("<BBHIH", major, minor, rev, build, min_bootloader)
    m += b"\x00" * (MANIFEST_SIZE - len(m))
    assert len(m) == MANIFEST_SIZE
    return m


def split_dfu_suffix(data):
    """(payload, suffix): the 16-byte DFU suffix the platform's dfu-suffix
    appends to firmware.bin before this script runs, or (data, b"")."""
    if len(data) > 16 and data[-8:-5] == b"UFD" and data[-5] == 16:
        return data[:-16], data[-16:]
    return data, b""


def with_dfu_suffix(image, suffix):
    """`image` with `suffix` re-appended and its CRC recomputed (DFU 1.1: the
    CRC-32 of everything before the CRC field, without the final XOR)."""
    if not suffix:
        return image
    body = image + suffix[:12]
    crc = zlib.crc32(body) ^ 0xFFFFFFFF
    return body + struct.pack("<I", crc)


def git_hash_bytes(text):
    text = (text or "").strip()
    try:
        return bytes.fromhex(text[:8].rjust(8, "0"))
    except ValueError:
        return b"\x00" * 4


def _main(argv):
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("input")
    ap.add_argument("output")
    ap.add_argument("--version", required=True, help="major.minor.rev+build")
    ap.add_argument("--board", required=True, type=lambda s: int(s, 0))
    ap.add_argument("--git", default="", help="short git hash (hex)")
    ap.add_argument("--ota", help="also write firmware.ota (manifest + image) here")
    a = ap.parse_args(argv)
    payload = open(a.input, "rb").read()
    v = parse_version(a.version)
    image = sign(payload, v, a.board, git_hash_bytes(a.git))
    open(a.output, "wb").write(image)
    if a.ota:
        open(a.ota, "wb").write(manifest(image, v, a.board) + image)
    return 0


def _pio():
    import os
    import re
    import subprocess

    Import("env")  # type: ignore  # noqa: F821
    penv = env  # type: ignore  # noqa: F821
    board_id = penv.GetProjectOption("custom_ota_board_id", "")
    if not board_id:
        return
    board_id = int(board_id, 0)
    root = penv.subst("$PROJECT_DIR")

    def version():
        text = open(os.path.join(root, "src", "version.h")).read()
        get = lambda n: int(re.search(r"#define\s+%s\s+(\d+)" % n, text).group(1))
        try:
            build = int(subprocess.run(["git", "rev-list", "--count", "HEAD"], cwd=root,
                                       capture_output=True, text=True, check=True).stdout)
        except (subprocess.CalledProcessError, FileNotFoundError, ValueError):
            build = 0
        return get("FW_MAJOR"), get("FW_MINOR"), get("FW_PATCH"), build

    def git():
        try:
            return subprocess.run(["git", "rev-parse", "--short=8", "HEAD"], cwd=root,
                                  capture_output=True, text=True, check=True).stdout
        except (subprocess.CalledProcessError, FileNotFoundError):
            return ""

    def make_image(source, target, env):
        path = str(target[0])
        # dfu-util strips the DFU suffix when it downloads, so the image is
        # signed without it and the suffix goes back on firmware.bin only.
        payload, suffix = split_dfu_suffix(open(path, "rb").read())
        v = version()
        image = sign(payload, v, board_id, git_hash_bytes(git()))
        open(path, "wb").write(with_dfu_suffix(image, suffix))
        ota = os.path.splitext(path)[0] + ".ota"
        open(ota, "wb").write(manifest(image, v, board_id) + image)
        print("OTA image: %s (%d B, version %d.%d.%d+%d, board 0x%02X) and %s"
              % (os.path.basename(path), len(image), v[0], v[1], v[2], v[3], board_id,
                 os.path.basename(ota)))

    penv.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", make_image)


if __name__ == "__main__":
    sys.exit(_main(sys.argv[1:]))
elif "Import" in globals() or "SCons" in sys.modules:
    _pio()
