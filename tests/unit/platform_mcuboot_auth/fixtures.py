"""Generate signed inputs and public trust anchor; verification happens in C."""

import hashlib
import os
from pathlib import Path
import struct
import sys


def tlv_value(data, offset, wanted):
    """Locate one value in the unprotected TLV area starting at offset."""
    end = offset + struct.unpack_from("<H", data, offset + 2)[0]
    offset += 4
    while offset < end:
        kind, length = struct.unpack_from("<HH", data, offset)
        offset += 4
        if kind == wanted:
            return slice(offset, offset + length)
        offset += length
    raise ValueError(f"Image has no TLV 0x{wanted:02x}")


def main():
    boot, key_path, output = map(Path, (sys.argv[1], sys.argv[2], sys.argv[4]))
    key_is_explicit = sys.argv[3] == "1"
    # An empty or mistyped explicit path must not turn into an ephemeral-key run.
    if key_is_explicit and not Path(sys.argv[2]).is_file():
        raise ValueError(f"KFSW_MCUBOOT_KEY is set but is not a file: '{sys.argv[2]}'")
    app = Path(__file__).resolve().parents[3] / "app"
    if "SB_CONFIG_BOOT_SIGNATURE_TYPE_ECDSA_P256=y" not in (app / "sysbuild.conf").read_text():
        raise ValueError("Reassess signature fixtures for the selected sysbuild algorithm")
    config = (app / "sysbuild/mcuboot.conf").read_text()
    if any(token in config for token in ("CONFIG_BOOT_SIGNATURE_", "CONFIG_BOOT_ECDSA_")):
        raise ValueError("Reassess signature fixtures for the MCUboot crypto overrides")
    sys.path.insert(0, str(boot / "scripts"))
    from imgtool import image, keys
    from imgtool.keys.ecdsa import ECDSA256P1

    # With KFSW_MCUBOOT_KEY unset and no default key (CI), a fresh P-256 key
    # exercises the same bootutil path.
    project = key_is_explicit or key_path.is_file()
    key = keys.load(str(key_path)) if project else ECDSA256P1.generate()
    if not isinstance(key, ECDSA256P1):
        raise ValueError("A readable project ECDSA P-256 private signing key is required")
    public = key.get_public_bytes()
    for development_key in boot.glob("root-ec-p256*.pem"):
        if keys.load(str(development_key)).get_public_bytes() == public:
            raise ValueError("Select the project key, not a public development key")

    payload = output.parent / "payload.bin"
    payload.write_bytes(bytes(range(256)) * 4)

    def signed(signer):
        img = image.Image(header_size=512, pad_header=True, align=8, slot_size=16384)
        img.load(str(payload))
        img.create(signer, "hash", None)
        return bytes(img.payload)

    valid = signed(key)
    altered = bytearray(valid)
    altered[512 + 17] ^= 1
    wrong_key = signed(ECDSA256P1.generate())

    # These two pass key lookup and the digest check: only ECDSA can reject them.
    body_end = 512 + payload.stat().st_size
    keyhash = image.TLV_VALUES["KEYHASH"]
    replaced_keyhash = bytearray(wrong_key)
    replaced_keyhash[tlv_value(wrong_key, body_end, keyhash)] = valid[
        tlv_value(valid, body_end, keyhash)
    ]
    recomputed_digest = bytearray(altered)
    recomputed_digest[tlv_value(altered, body_end, image.TLV_VALUES["SHA256"])] = (
        hashlib.sha256(altered[:body_end]).digest()
    )
    vectors = {
        "trusted_public_key": public,
        "valid_image": valid,
        "wrong_key_image": wrong_key,
        "unsigned_image": signed(None),
        "altered_image": altered,
        "replaced_keyhash_image": replaced_keyhash,
        "recomputed_digest_image": recomputed_digest,
    }
    # Only public material and image signatures enter the generated header.
    anchor = "project" if project else "ephemeral"
    output.write_text(f'#define KFSW_AUTH_TRUST_ANCHOR "{anchor}"\n' + "\n".join(
        f"static const unsigned char {name}[] = {{"
        + ",".join(f"0x{byte:02x}" for byte in data) + "};"
        for name, data in vectors.items()
    ) + "\n")
    os.chmod(output, 0o600)


if __name__ == "__main__":
    main()
