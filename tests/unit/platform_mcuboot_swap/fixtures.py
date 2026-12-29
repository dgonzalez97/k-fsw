"""Sign small images that differ in content; the C test boots them through MCUboot."""

from pathlib import Path
import struct
import sys

HEADER = 512


def main():
    boot, output = Path(sys.argv[1]), Path(sys.argv[2])
    golden_offset = int(sys.argv[3], 0)
    sys.path.insert(0, str(boot / "scripts"))
    from imgtool import image
    from imgtool.keys.ecdsa import ECDSA256P1

    # The bootloader test needs a trust anchor, not the project key.
    key = ECDSA256P1.generate()

    def signed(signer, fill, reset, size):
        body = bytearray(bytes((fill + index // 256) & 0xFF for index in range(size)))
        struct.pack_into("<II", body, 0, 0x20000000, reset | 1)
        payload = output.parent / f"payload-{fill}.bin"
        payload.write_bytes(body)
        img = image.Image(header_size=HEADER, pad_header=True, align=8, slot_size=0x6000)
        img.load(str(payload))
        img.create(signer, "hash", None)
        return bytes(img.payload)

    golden_reset = golden_offset + HEADER + 64
    vectors = {
        "trusted_public_key": key.get_public_bytes(),
        # Different lengths, so a swap must move unequal images both ways.
        "old_image": signed(key, 0x10, 0x100, 9000),
        "new_image": signed(key, 0x50, 0x100, 5000),
        "golden_image": signed(key, 0x90, golden_reset, 3000),
        "golden_other_key": signed(ECDSA256P1.generate(), 0x90, golden_reset, 3000),
        "golden_other_address": signed(key, 0xA0, 0x100, 3000),
    }
    output.write_text("\n".join(
        f"static const unsigned char {name}[] = {{"
        + ",".join(f"0x{byte:02x}" for byte in data) + "};"
        for name, data in vectors.items()
    ) + "\n")


if __name__ == "__main__":
    main()
