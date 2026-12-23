"""Self-test for scripts/ota_image.py: it must write exactly what imgtool 2.5.2
writes. The reference is the imgtool fixture the C parser is tested against
(test/test_ota_image/imgtool_fixture.h, made by gen_imgtool_fixture.py).

    python3 tools/test_ota_image_py.py
"""
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import ota_image  # noqa: E402


def fixture_bytes():
    text = open(os.path.join(ROOT, "test", "test_ota_image", "imgtool_fixture.h")).read()
    body = text[text.index("{") + 1:text.rindex("}")]
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body))


def main():
    # Same payload as gen_imgtool_fixture.py.
    payload = bytearray(struct.pack("<II", 0x20020000, 0x08010201 + 0x40))
    payload += bytes(((i * 7 + 3) & 0xFF) for i in range(1000 - 8))
    ours = ota_image.sign(payload, ota_image.parse_version("1.2.3+45"), 0x01,
                          ota_image.git_hash_bytes("6fb1a661"))
    ref = fixture_bytes()
    if ours != ref:
        for i, (a, b) in enumerate(zip(ours, ref)):
            if a != b:
                print("FAIL: first difference at 0x%x (ours %02x, imgtool %02x)" % (i, a, b))
                break
        print("FAIL: ours %d B, imgtool %d B" % (len(ours), len(ref)))
        return 1
    m = ota_image.manifest(ours, (1, 2, 3, 45), 0x01)
    assert len(m) == 64 and m[:4] == b"POTA"
    try:
        ota_image.sign(b"\0" * ota_image.SLOT_SIZE, (0, 0, 0, 0), 1, b"\0" * 4)
        print("FAIL: an image over the slot size was accepted")
        return 1
    except ValueError:
        pass
    print("OK: scripts/ota_image.py matches imgtool (%d B)" % len(ours))
    return 0


if __name__ == "__main__":
    sys.exit(main())
