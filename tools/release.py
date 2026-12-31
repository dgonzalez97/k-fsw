#!/usr/bin/env python3
"""Check release inputs and compare two MCUboot application builds."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

import yaml
from west.manifest import Manifest

from requirement_trace import REQUIREMENTS, SCHEMA, load_requirements

REPO = Path(__file__).resolve().parents[1]
WORKSPACE = REPO.parent
# The image travels as an FTP path, at most 95 characters; 64 leaves room for a
# directory in front of it.
IMAGE_NAME_LIMIT = 64


def run(*args, cwd=WORKSPACE):
    output = subprocess.check_output(args, cwd=cwd, text=True)
    return output if "-z" in args else output.strip()


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def required(name):
    value = os.environ.get(name)
    if not value:
        raise ValueError(f"{name} is required")
    return value


def projects():
    manifest = Manifest.from_topdir(str(WORKSPACE))
    return [p for p in manifest.projects[1:] if manifest.is_active(p)]


def checked_pin(project, revision):
    # A tag may be absent from a shallow checkout. Only a full SHA is a direct pin.
    pin = getattr(project, "revision", "")
    if re.fullmatch(r"[0-9a-fA-F]{40}", pin) and revision != pin.lower():
        raise ValueError(f"{project.name}: revision {revision} differs from west pin {pin}")
    return revision


def source_state(frozen):
    expected = {p["name"]: p for p in frozen["manifest"]["projects"]}
    active = projects()
    if set(expected) != {p.name for p in active}:
        raise ValueError("Frozen manifest must contain every active west project")
    for project in active:
        if expected[project.name].get("path") != project.path or expected[project.name].get("url") != project.url:
            raise ValueError(f"{project.name}: frozen path or URL differs from west")
    revisions = {}
    for name, path, wanted in [("k-fsw", REPO, required("KFSW_RELEASE_SOURCE"))] + [
        (p.name, Path(p.abspath), checked_pin(p, expected[p.name]["revision"])) for p in active
    ]:
        if not re.fullmatch(r"[0-9a-f]{40}", wanted):
            raise ValueError(f"{name}: a full commit SHA is required")
        revisions[name] = checked_revision(name, path, wanted)
    return revisions


def clean_source(name, path, *, allowed_outputs=()):
    changed = run("git", "diff", "--name-only", "-z", "HEAD", cwd=path).split("\0")
    untracked = run("git", "ls-files", "--others", "--exclude-standard", "-z", cwd=path).split("\0")
    # Generated outputs may be untracked, but never hide edits to tracked sources.
    unexplained = (set(changed) | (set(untracked) - set(allowed_outputs))) - patched_files(name) - {""}
    if unexplained:
        raise ValueError(f"{name}: source tree is dirty: {', '.join(sorted(unexplained))}")


def checked_revision(name, path, wanted, *, allowed_outputs=()):
    head = run("git", "rev-parse", "HEAD", cwd=path)
    if head != wanted:
        raise ValueError(f"{name}: checkout differs from required revision {wanted}")
    clean_source(name, path, allowed_outputs=allowed_outputs)
    return head


def patched_files(name):
    if name != "zephyr":
        return set()
    patches = [REPO / "patches/zephyr" / filename for filename in (
        "shell-tab-help.patch", "zms-close-error.patch", "nvs-close-error.patch",
    )]
    run(str(REPO / "tools/zephyr-patch.sh"), "--check", str(WORKSPACE / "zephyr"))
    files = {
        line[6:].strip()
        for patch in patches
        for line in patch.read_text().splitlines()
        if line.startswith("+++ b/")
    }
    # Reconstruct the permitted result from HEAD; path allowlisting alone
    # would also admit unrelated edits inside a patched file.
    with tempfile.TemporaryDirectory(prefix="kfsw-release-patches-") as directory:
        fixture = Path(directory)
        for filename in files:
            target = fixture / filename
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(subprocess.check_output(
                ["git", "show", f"HEAD:{filename}"], cwd=WORKSPACE / "zephyr"))
        for patch in patches:
            reverse = subprocess.run(
                ["git", "apply", "--check", "--reverse", str(patch)], cwd=fixture,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
            if reverse.returncode != 0:
                run("git", "apply", str(patch), cwd=fixture)
        for filename in files:
            if (fixture / filename).read_bytes() != (WORKSPACE / "zephyr" / filename).read_bytes():
                raise ValueError(f"zephyr: source differs from approved patches: {filename}")
    return files


def check_inputs():
    version = required("KFSW_IMAGE_VERSION")
    match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)\+(\d+)", version)
    if not match or any(int(v) > limit for v, limit in zip(
        match.groups(), (255, 255, 65535, 4294967295), strict=True
    )):
        raise ValueError("KFSW_IMAGE_VERSION must fit MCUboot major.minor.patch+build")
    epoch = required("SOURCE_DATE_EPOCH")
    if not epoch.isdecimal() or int(epoch) > 253402300799:
        raise ValueError("SOURCE_DATE_EPOCH must be a valid UTC Unix timestamp")
    frozen_path = Path(required("KFSW_RELEASE_MANIFEST")).resolve()
    frozen = yaml.safe_load(frozen_path.read_text())
    revisions = source_state(frozen)
    sdk = Path(required("ZEPHYR_SDK_INSTALL_DIR")).resolve()
    compiler = sdk / "gnu/arm-zephyr-eabi/bin/arm-zephyr-eabi-gcc"
    compiler_hash = sha256(compiler)
    if compiler_hash != required("KFSW_RELEASE_COMPILER_SHA256"):
        raise ValueError("Compiler does not match KFSW_RELEASE_COMPILER_SHA256")
    key_path = Path(required("KFSW_MCUBOOT_KEY")).resolve()
    mcuboot = WORKSPACE / "bootloader/mcuboot"
    sys.path.insert(0, str(mcuboot / "scripts"))
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec

    key = serialization.load_pem_private_key(key_path.read_bytes(), password=None)
    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(key.curve, ec.SECP256R1):
        raise ValueError("A readable ECDSA P-256 private signing key is required")
    def public_bytes(key):
        return key.public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)

    public = public_bytes(key.public_key())
    fingerprint = hashlib.sha256(public).hexdigest()
    for relative in run("git", "ls-files", "*.pem", cwd=mcuboot).splitlines():
        try:
            pem = (mcuboot / relative).read_bytes()
            development_key = serialization.load_pem_private_key(pem, password=None).public_key()
        except (ValueError, TypeError):
            try:
                development_key = serialization.load_pem_public_key(pem)
            except (ValueError, TypeError):
                continue
        if public_bytes(development_key) == public:
            raise ValueError("Signing key matches a development key shipped with MCUboot")
    return {
        "version": version,
        "source_date_epoch": int(epoch),
        "sources": revisions,
        "manifest_sha256": sha256(frozen_path),
        "compiler_sha256": compiler_hash,
        "compiler": run(str(compiler), "--version").splitlines()[0],
        "sdk_version": (sdk / "sdk_version").read_text().strip(),
        "python": sys.version,
        "ninja": run("ninja", "--version"),
        "cmake": run("cmake", "--version").splitlines()[0],
        "west": run(str(WORKSPACE / ".venv/bin/west"), "--version"),
        "signing_public_key_sha256": fingerprint,
    }


def verify_build(build, inputs):
    from imgtool import keys
    from imgtool.image import Image, VerifyResult

    cache = (build / "app/CMakeCache.txt").read_text()
    compiler = re.search(r"^CMAKE_C_COMPILER:(?:FILEPATH|STRING)=(.+)$", cache, re.MULTILINE)
    if not compiler or sha256(Path(compiler[1])) != inputs["compiler_sha256"]:
        raise ValueError("Build used a different compiler")
    app = build / "app/zephyr"
    image = app / "zephyr.signed.bin"
    key = keys.load(required("KFSW_MCUBOOT_KEY"))
    result, *_ = Image.verify(str(image), key)
    if result != VerifyResult.OK:
        raise ValueError(f"{build.name}: image signature verification failed")
    version = struct.unpack_from("<BBHI", image.read_bytes(), 20)
    if f"{version[0]}.{version[1]}.{version[2]}+{version[3]}" != inputs["version"]:
        raise ValueError("MCUboot image version differs from application version")
    public = key.get_public_bytes()
    generated = list((build / "mcuboot").rglob("autogen-pubkey.c"))
    if len(generated) != 1:
        raise ValueError("Cannot find the bootloader's generated trust key")
    key_bytes = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})\b", generated[0].read_text()))
    if public not in key_bytes:
        raise ValueError("Bootloader trust key differs from the image signing key")
    return sha256(app / "zephyr.bin")


def image_name(target, describe):
    name = f"kfsw-{target}-{describe}.signed.bin"
    if not re.fullmatch(r"[A-Za-z0-9._-]+", name):
        raise ValueError(f"Release image name needs letters, digits, '.', '_' or '-': {name}")
    if len(name) > IMAGE_NAME_LIMIT:
        raise ValueError(f"Release image name is longer than {IMAGE_NAME_LIMIT} characters: {name}")
    return name


def build_recovery(output, target, env):
    """The image that lives in the golden partition, built from the same tree.

    A release that carries only the flight image leaves a board with an empty
    recovery partition, so there is nothing to fall back to on the day it is
    needed. This release tool currently packages recovery only for the L496.
    """
    profile = REPO / "config/profiles/nucleo-golden.conf"
    if target != "nucleo_l496zg":
        return None
    if not profile.is_file():
        raise ValueError(f"Missing recovery profile for {target}: {profile}")
    build = output / "build-golden"
    recovery_env = env.copy()
    recovery_env["KFSW_GOLDEN_BUILD_DIR"] = str(build)
    with (output / "build-golden.log").open("w") as log:
        subprocess.run(["bash", str(REPO / "tools/golden.sh"), "build"],
                       cwd=REPO, env=recovery_env, stdout=log, stderr=subprocess.STDOUT,
                       check=True)
    return build / "app/zephyr/zephyr.signed.bin"


def configuration_hashes(build, parts=("app", "mcuboot")):
    hashes = {}
    for part in parts:
        config = build / part / "zephyr/.config"
        hashes[str(config.relative_to(build))] = sha256(config)
    return hashes


def build_release(output, target):
    output.mkdir(parents=True, exist_ok=False)
    artifacts = output / "artifacts"
    artifacts.mkdir()
    bundle = {
        "schema_version": 1,
        "target": target,
        "status": "FAIL",
        "results": {name: "NOT RUN" for name in (
            "requirements", "inputs", "build-a", "build-b", "reproducibility", "recovery", "final_inputs",
        )},
        "hil": "NOT RUN",
        "configuration_sha256": {},
    }
    try:
        assemble_release(output, target, bundle)
        bundle["status"] = "PASS"
    except (ValueError, KeyError, OSError, subprocess.CalledProcessError) as error:
        bundle["results"][bundle["current_check"]] = "FAIL"
        bundle["error"] = str(error)
        raise
    finally:
        bundle.pop("current_check", None)
        bundle["artifacts"] = {
            str(p.relative_to(artifacts)): sha256(p)
            for p in sorted(artifacts.rglob("*")) if p.is_file()
        }
        (artifacts / "release.json").write_text(json.dumps(bundle, indent=2) + "\n")
    print(f"PASS: matching unsigned payloads; signatures and bootloader key verified: {artifacts}")


def assemble_release(output, target, bundle):
    artifacts = output / "artifacts"
    bundle["current_check"] = "requirements"
    load_requirements()
    shutil.copy2(REQUIREMENTS, artifacts / "requirements.json")
    shutil.copy2(SCHEMA, artifacts / "requirements.schema.json")
    bundle["results"]["requirements"] = "PASS"
    bundle["current_check"] = "inputs"
    inputs = check_inputs()
    bundle.update(inputs)
    bundle["results"]["inputs"] = "PASS"
    name = image_name(target, run("git", "describe", "--tags", "--always", cwd=REPO))
    hashes = []
    env = os.environ.copy()
    env.update(KFSW_RELEASE_BUILD="1", KFSW_SYSBUILD="1", KFSW_PRISTINE="always",
               ZEPHYR_TOOLCHAIN_VARIANT="zephyr")
    for suffix in ("a", "b"):
        bundle["current_check"] = f"build-{suffix}"
        build = output / f"build-{suffix}"
        env["KFSW_BUILD_DIR"] = str(build)
        with (output / f"build-{suffix}.log").open("w") as log:
            subprocess.run(["bash", str(REPO / "tools/build.sh"), target],
                           cwd=REPO, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
        hashes.append(verify_build(build, inputs))
        bundle["configuration_sha256"][build.name] = configuration_hashes(build)
        if check_inputs() != inputs:
            raise ValueError("Release inputs changed during the build")
        bundle["results"][build.name] = "PASS"
    bundle["current_check"] = "reproducibility"
    if hashes[0] != hashes[1]:
        raise ValueError("Unsigned application payloads differ between builds")
    bundle["results"]["reproducibility"] = "PASS"
    for part in ("app", "mcuboot"):
        source = output / "build-a" / part / "zephyr"
        destination = artifacts / part
        destination.mkdir()
        for artifact in (".config", "zephyr.dts", "zephyr.map", "zephyr.bin", "zephyr.elf",
                         "zephyr.signed.bin", "zephyr.hex"):
            if (source / artifact).is_file():
                shutil.copy2(source / artifact, destination / artifact)
    shutil.copy2(required("KFSW_RELEASE_MANIFEST"), artifacts / "west-frozen.yml")
    shutil.copy2(artifacts / "app" / "zephyr.signed.bin", artifacts / name)
    bundle["image"] = name

    bundle["current_check"] = "recovery"
    recovery = build_recovery(output, target, env)
    if recovery is not None:
        verify_build(output / "build-golden", inputs)
        recovery_name = f"kfsw-{target}-recovery.signed.bin"
        shutil.copy2(recovery, artifacts / recovery_name)
        bundle["configuration_sha256"]["build-golden"] = configuration_hashes(output / "build-golden")
        bundle["results"]["recovery"] = "PASS"
        bundle["recovery_image"] = recovery_name
        bundle["recovery_image_bytes"] = (artifacts / recovery_name).stat().st_size
    else:
        bundle["recovery_image"] = None
        bundle["results"]["recovery"] = "NOT APPLICABLE"
    bundle["unsigned_payload_sha256"] = hashes[0]
    bundle["current_check"] = "final_inputs"
    if check_inputs() != inputs:
        raise ValueError("Release inputs changed during the build")
    bundle["results"]["final_inputs"] = "PASS"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("check", "build", "freeze"))
    parser.add_argument("--output", type=Path)
    parser.add_argument("--target", default="nucleo_l496zg")
    args = parser.parse_args()
    if args.action == "freeze":
        frozen = {"manifest": {"version": "1.2", "projects": [
            {"name": p.name, "url": p.url, "path": p.path,
             "revision": checked_pin(p, run("git", "rev-parse", "HEAD", cwd=p.abspath))} for p in projects()
        ], "self": {"path": "k-fsw"}}}
        print(yaml.safe_dump(frozen, sort_keys=False), end="")
    elif args.action == "check":
        inputs = check_inputs()
        if args.output:
            args.output.write_text(json.dumps(inputs, indent=2) + "\n")
        print("Release inputs checked")
    else:
        if args.output is None:
            parser.error("build requires --output")
        build_release(args.output.resolve(), args.target)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, subprocess.CalledProcessError) as error:
        print(f"Release check failed: {error}", file=sys.stderr)
        sys.exit(1)
