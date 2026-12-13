# Image signature validation

This native suite exercises the unmodified MCUboot `bootutil_img_validate`
implementation against Zephyr simulated flash. Hashing, TLV parsing, key lookup,
ASN.1 parsing and ECDSA verification are real. No validation result is mocked.
It accepts a signed image and rejects a different signing key, an unsigned image
with a valid SHA-256 TLV, and a signed image with exactly one payload byte flipped.
Those three rejections happen at key lookup, at the missing signature and at the
digest comparison, without signature verification. Two further cases reach ECDSA,
which alone can reject them: the other-key image carrying the trusted key's
KEYHASH, and the altered payload with its SHA-256 TLV recomputed and the original
KEYHASH and signature kept.

The project selects ECDSA P-256 in `app/sysbuild.conf`; the MCUboot fragment at
`app/sysbuild/mcuboot.conf` leaves that selection and its default TinyCrypt
backend unchanged. Fixture generation fails if those signature selections change.
The unprotected TLV allow list is enabled, as it is by default in the Zephyr
MCUboot build.
The test uses the same upstream TinyCrypt and ASN.1 sources as the Zephyr
bootloader build. Its minimal test configuration omits swap machinery, watchdogs,
board hooks and fault injection hardening. It uses overwrite-mode trailer bounds
for the isolated validation call rather than the target swap state machine. This checks the boot validation
primitive, not the complete boot control flow or instruction execution on target.
Physical acceptance and signing key custody remain outside this software check.

Set `KFSW_MCUBOOT_KEY` to the same ECDSA P-256 private key used for the sysbuild
composition. The default is `~/.config/kfsw/mcuboot-signing-key.pem`, matching the
project scripts. Configuration fails if the variable is set but does not name a
file. Only when it is unset and the default file is absent (as in CI) does the
suite sign with a fresh P-256 key generated for the run: the same bootutil checks
run and the log says `trust anchor: ephemeral`. Such a run is not evidence about
the project key; that needs a log saying `trust anchor: project`. Public
development keys are rejected. The key is read without modification. Generated fixtures contain only
the public trust anchor and images, never private key bytes. The other signing
key is generated in memory and discarded. No private material is committed.

Run the `kfsw.platform.mcuboot_auth` scenario on `native_sim/native/64` with the
workspace unit-test helper and an output directory outside the source tree.
The six cases are software selectors for KFSW-BOOT-001. A successful native run
does not show that an invalid image never executes on NUCLEO.
