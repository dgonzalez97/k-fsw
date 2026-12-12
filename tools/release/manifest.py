#!/usr/bin/env python3
"""Record release build inputs and compare unsigned image hashes."""

import argparse
import copy
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from west.manifest import Manifest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import release
from requirement_trace import load_requirements, unique_keys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "ci"))
import golden

REPO = release.REPO
IMAGES = {
    "linux": ("linux", "native_sim/native/64", "zephyr/zephyr.exe"),
    "nucleo_l496zg": ("nucleo_l496zg", "nucleo_l496zg", "zephyr/zephyr.bin"),
    "nucleo_l496zg-golden": (
        "ci-golden-nucleo_l496zg", "nucleo_l496zg", "app/zephyr/zephyr.bin"),
    "nucleo_f746zg-golden": (
        "ci-golden-nucleo_f746zg", "nucleo_f746zg", "app/zephyr/zephyr.bin"),
}
REQUIRED_IMAGES = set(IMAGES) - {"nucleo_f746zg-golden"}


def check_version(version):
    if not isinstance(version, str) or not re.fullmatch(r"[0-9A-Za-z][0-9A-Za-z.+_-]{0,39}", version):
        raise ValueError("Version needs 1 to 40 letters, digits, '.', '+', '_' or '-'")
    return version


def source_state(*, allowed_outputs=()):
    manifest = Manifest.from_file(REPO / "west.yml")
    release.clean_source("k-fsw", REPO, allowed_outputs=allowed_outputs)
    sources = {"k-fsw": release.run("git", "rev-parse", "HEAD", cwd=REPO)}
    projects = {}
    for project in manifest.projects[1:]:
        if not manifest.is_active(project):
            continue
        path = Path(project.abspath)
        try:
            declared = release.run("git", "rev-parse", f"{project.revision}^{{commit}}", cwd=path)
        except subprocess.CalledProcessError:
            if re.fullmatch(r"[0-9a-fA-F]{40}", project.revision):
                raise
            try:
                declared = release.run("git", "rev-parse", "refs/heads/manifest-rev^{commit}", cwd=path)
            except subprocess.CalledProcessError as error:
                raise ValueError(
                    f"{project.name}: cannot resolve declared revision {project.revision!r}; "
                    "refs/heads/manifest-rev is missing or not a commit"
                ) from error
        commit = release.checked_revision(project.name, path, declared)
        projects[project.name] = {
            "path": project.path, "url": project.url,
            "revision": project.revision, "commit": commit,
        }
    sources["west"] = projects
    sources["west_manifest_sha256"] = release.sha256(REPO / "west.yml")
    sources["zephyr_patches"] = {
        str(path.relative_to(REPO)): release.sha256(path)
        for path in sorted((REPO / "patches/zephyr").glob("*.patch"))
    }
    return sources


def check_banner(sources, allowed_outputs):
    banner_repo = release.WORKSPACE / "k-fsw"
    release.checked_revision("k-fsw banner", banner_repo, sources["k-fsw"],
                             allowed_outputs=allowed_outputs)


def check_epoch(value):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9]{1,12}", value) or int(value) > 253402300799:
        raise ValueError("SOURCE_DATE_EPOCH must be a valid UTC Unix timestamp")
    return str(int(value))


def check_names(names):
    names = set(names)
    if not REQUIRED_IMAGES <= names or names - IMAGES.keys():
        raise ValueError("Manifest must contain the required images and only supported images")
    return sorted(names)


def recipes(names):
    result = {}
    for name in names:
        directory, board, artifact = IMAGES[name]
        recipe = {"directory": directory, "board": board, "artifact": artifact,
                  "extra_conf": ["config/profiles/release-manifest.conf"]}
        if name.endswith("-golden"):
            recipe["golden"] = golden.RECOVERY[board]
        result[name] = recipe
    # JSON receipts represent recipe tuples as arrays.
    return json.loads(json.dumps(result))


def build_inputs(version, names, *, epoch=None, allowed_outputs=()):
    check_version(version)
    names = check_names(names)
    load_requirements()
    sources = source_state(allowed_outputs=allowed_outputs)
    check_banner(sources, allowed_outputs)
    supplied = os.environ.get("SOURCE_DATE_EPOCH", epoch)
    if supplied is None:
        supplied = release.run("git", "show", "-s", "--format=%ct", "HEAD", cwd=REPO)
    return {"version": version, "sources": sources, "source_date_epoch": check_epoch(supplied),
            "recipes": recipes(names), "build_tools": {
                "python": sys.version,
                "cmake": release.run("cmake", "--version").splitlines()[0],
                "ninja": release.run("ninja", "--version"),
                "west": release.run(sys.executable, "-m", "west", "--version"),
            }}


def read_json(path):
    return json.loads(path.read_text(), object_pairs_hook=unique_keys)


def write_json(path, value):
    with path.open("x") as stream:
        stream.write(json.dumps(value, indent=2, sort_keys=True) + "\n")


def prepare(builds, version, names, allowed_outputs=()):
    inputs = build_inputs(version, names, allowed_outputs=allowed_outputs)
    builds.mkdir(parents=True, exist_ok=False)
    write_json(builds / "build-inputs.json", {"schema_version": 1, "inputs": inputs})
    return inputs


def receipt_inputs(builds, version, names, allowed_outputs, *, complete=True):
    receipt = read_json(builds / "build-inputs.json")
    if not isinstance(receipt, dict) or type(receipt.get("schema_version")) is not int or receipt["schema_version"] != 1:
        raise ValueError("Unsupported build receipt schema_version")
    inputs = receipt.get("inputs")
    if not isinstance(inputs, dict):
        raise ValueError("Build receipt must contain inputs")
    actual = build_inputs(version, names, epoch=inputs["source_date_epoch"], allowed_outputs=allowed_outputs)
    mismatches = differences(inputs, actual, "build_inputs")
    if mismatches:
        raise ValueError("Build inputs changed: " + "; ".join(mismatches))
    if complete and receipt.get("complete") is not True:
        raise ValueError("Build receipt is incomplete; run the build driver")
    return receipt


def linux_comparison(image, objcopy):
    header = image.read_bytes()[:18]
    if len(header) < 18 or header[:4] != b"\x7fELF" or header[4] not in (1, 2) or header[5] not in (1, 2):
        raise ValueError("Linux image must be an ELF executable")
    byteorder = "little" if header[5] == 1 else "big"
    if int.from_bytes(header[16:18], byteorder) not in (2, 3):
        raise ValueError("Linux image must be an executable or PIE ELF")
    with tempfile.TemporaryDirectory(prefix="kfsw-linux-comparison-") as temporary:
        normalized = Path(temporary) / "normalized.elf"
        release.run(str(objcopy), "--strip-debug", "--remove-section=.note.gnu.build-id",
                    str(image), str(normalized))
        return {"normalization": "elf-strip-debug-remove-gnu-build-id-v1",
                "tool": {"version": release.run(str(objcopy), "--version").splitlines()[0],
                         "sha256": release.sha256(objcopy)},
                "sha256": release.sha256(normalized), "size_bytes": normalized.stat().st_size}


def cache_values(path):
    values = {}
    for line in path.read_text().splitlines():
        match = re.fullmatch(r"([^/#][^:]*):[^=]+=(.*)", line)
        if match:
            values[match[1]] = match[2]
    return values


def repo_paths(value):
    paths = []
    for item in value.split(";"):
        if not item:
            continue
        path = Path(item)
        if not path.is_absolute():
            path = REPO / "app" / path
        paths.append(str(path.resolve().relative_to(REPO)))
    return paths


def image_state(name, builds, version):
    directory, board, artifact = IMAGES[name]
    build = builds / directory
    app = build / "app" if artifact.startswith("app/") else build
    cache = cache_values(app / "CMakeCache.txt")
    root_cache = cache_values(build / "CMakeCache.txt")
    if Path(cache["APPLICATION_SOURCE_DIR"]).resolve() != REPO / "app":
        raise ValueError(f"{name}: build belongs to a different source checkout")
    actual_board = cache["CACHED_BOARD"]
    if actual_board != board and not (board.startswith("nucleo_") and actual_board.startswith(board + "/")):
        raise ValueError(f"{name}: unexpected board {actual_board}")
    if cache.get("KFSW_IMAGE_VERSION") != version:
        raise ValueError(f"{name}: build must set KFSW_IMAGE_VERSION={version}")
    config = (app / "zephyr/.config").read_text().splitlines()
    for symbol in ("BUILD_OUTPUT_STRIP_PATHS", "CSP_REPRODUCIBLE_BUILDS"):
        if f"CONFIG_{symbol}=y" not in config:
            raise ValueError(f"{name}: CONFIG_{symbol}=y is required")
    golden = "CONFIG_KFSW_GOLDEN_IMAGE=y" in config
    if golden != name.endswith("-golden"):
        raise ValueError(f"{name}: Golden configuration differs from the image name")
    compiler = Path(cache["CMAKE_C_COMPILER"])
    sdk = Path(cache["ZEPHYR_SDK_INSTALL_DIR"])
    profiles = repo_paths(cache.get("CONF_FILE", ""))
    profiles += repo_paths(cache.get("EXTRA_CONF_FILE", ""))
    if app != build:
        profiles += repo_paths(root_cache.get("EXTRA_CONF_FILE", ""))
    overlays = repo_paths(cache.get("DTC_OVERLAY_FILE", ""))
    overlays += repo_paths(root_cache.get("EXTRA_DTC_OVERLAY_FILE", ""))
    image = build / artifact
    state = {
        "board": actual_board,
        "profiles": profiles,
        "overlays": overlays,
        "mcuboot_overlays": repo_paths(root_cache.get("mcuboot_EXTRA_DTC_OVERLAY_FILE", "")),
        "artifact": artifact,
        "sha256": release.sha256(image),
        "size_bytes": image.stat().st_size,
        "toolchain": {
            "variant": cache["ZEPHYR_TOOLCHAIN_VARIANT"],
            "sdk_version": (sdk / "sdk_version").read_text().strip(),
            "compiler": release.run(str(compiler), "--version").splitlines()[0],
            "compiler_sha256": release.sha256(compiler),
        },
    }

    state["profiles"] = list(dict.fromkeys(state["profiles"]))
    state["configuration_sha256"] = release.configuration_hashes(
        build, ("app", "mcuboot") if app != build else (".",))
    state["required_flags"] = {symbol: True for symbol in (
        "BUILD_OUTPUT_STRIP_PATHS", "CSP_REPRODUCIBLE_BUILDS")}
    state["comparison"] = (linux_comparison(image, Path(cache["CMAKE_OBJCOPY"])) if name == "linux"
                           else {"normalization": "raw-unsigned-bin-v1", "sha256": state["sha256"],
                                 "size_bytes": state["size_bytes"]})
    return state


def collect(version, builds, names=None, *, allowed_outputs=(), finish=False):
    check_version(version)
    names = check_names(names if names is not None else REQUIRED_IMAGES | {
        name for name, (directory, _, _) in IMAGES.items() if (builds / directory).exists()
    })
    receipt = receipt_inputs(builds, version, names, allowed_outputs, complete=not finish)
    images = {name: image_state(name, builds, version) for name in names}
    if receipt != receipt_inputs(builds, version, names, allowed_outputs, complete=not finish):
        raise ValueError("Build receipt changed while collecting the manifest")
    return {"schema_version": 2, **receipt["inputs"], "images": images}


def load_manifest(path):
    manifest = read_json(path)
    if not isinstance(manifest, dict) or type(manifest.get("schema_version")) is not int or manifest["schema_version"] != 2:
        raise ValueError("Unsupported manifest schema_version")
    check_version(manifest.get("version"))
    check_epoch(manifest.get("source_date_epoch"))
    images = manifest.get("images")
    if not isinstance(images, dict):
        raise ValueError("Manifest has an invalid image list")
    check_names(images)
    if not isinstance(manifest.get("recipes"), dict):
        raise ValueError("Manifest must contain recipes")
    for name, image in images.items():
        if not isinstance(image, dict) or not isinstance(image.get("comparison"), dict):
            raise ValueError(f"{name}: missing comparison metadata")
    return manifest


def comparison_fields(manifest):
    result = copy.deepcopy(manifest)
    for image in result["images"].values():
        for field in ("sha256", "size_bytes", "configuration_sha256"):
            del image[field]
    return result


def allowed_manifest(path, version):
    expected = REPO / "release" / f"manifest-{check_version(version)}.json"
    if path.absolute() == expected and not path.is_symlink():
        return (str(expected.relative_to(REPO)),)
    return ()


def differences(expected, actual, prefix=""):
    if isinstance(expected, dict) and isinstance(actual, dict):
        result = []
        for key in sorted(expected.keys() | actual.keys()):
            field = f"{prefix}.{key}" if prefix else key
            if key not in expected or key not in actual:
                result.append(f"MISMATCH {field}: missing or unexpected field")
            else:
                result.extend(differences(expected[key], actual[key], field))
        return result
    if type(expected) is not type(actual) or expected != actual:
        return [f"MISMATCH {prefix}: expected {expected!r}, got {actual!r}"]
    return []


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    for action in ("write", "prepare", "finish"):
        command = commands.add_parser(action)
        command.add_argument("--version", required=True)
        command.add_argument("--builds", required=True, type=Path)
        if action == "write":
            command.add_argument("--output", type=Path)
        else:
            command.add_argument("--without-f746", action="store_true")
            command.add_argument("--manifest", type=Path)
    verify = commands.add_parser("verify")
    verify.add_argument("manifest", type=Path)
    verify.add_argument("--builds", required=True, type=Path)
    info = commands.add_parser("info", help="print rebuild inputs")
    info.add_argument("manifest", type=Path)
    info.add_argument("--field", choices=("version", "images", "source_date_epoch"), required=True)
    args = parser.parse_args(argv)
    if args.action in ("prepare", "finish"):
        names = REQUIRED_IMAGES if args.without_f746 else set(IMAGES)
        allowed = ()
        if args.manifest:
            expected = load_manifest(args.manifest)
            if expected["version"] != args.version:
                raise ValueError("Input manifest version differs from build version")
            allowed = allowed_manifest(args.manifest, args.version)
        if args.action == "prepare":
            inputs = prepare(args.builds.resolve(), args.version, names, allowed)
            print(inputs["source_date_epoch"])
        else:
            collect(args.version, args.builds.resolve(), names, allowed_outputs=allowed, finish=True)
            receipt = args.builds / "build-inputs.json"
            value = read_json(receipt)
            value["complete"] = True
            receipt.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")
        return 0
    if args.action == "write":
        check_version(args.version)
        output = args.output or REPO / "release" / f"manifest-{args.version}.json"
        if output.exists():
            raise FileExistsError(output)
        result = collect(args.version, args.builds.resolve())
        output.parent.mkdir(parents=True, exist_ok=True)
        write_json(output, result)
        print(output)
        return 0
    manifest_digest = release.sha256(args.manifest)
    expected = load_manifest(args.manifest)
    if args.action == "info":
        value = expected[args.field]
        print("\n".join(sorted(value)) if isinstance(value, dict) else value)
        return 0
    allowed = allowed_manifest(args.manifest, expected["version"])
    actual = collect(expected["version"], args.builds.resolve(), expected["images"], allowed_outputs=allowed)
    mismatches = differences(comparison_fields(expected), comparison_fields(actual))
    if release.sha256(args.manifest) != manifest_digest:
        mismatches.append("MISMATCH manifest.sha256: input manifest changed during verification")
    for mismatch in mismatches:
        print(mismatch)
    print("Comparison scope: raw unsigned MCU payloads; normalized Linux executable "
          "(strip debug and GNU build ID)")
    print("VERIFY RESULT: FAIL" if mismatches else "VERIFY RESULT: PASS")
    return int(bool(mismatches))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, KeyError, OSError, subprocess.CalledProcessError) as error:
        print(f"Manifest check failed: {error}", file=sys.stderr)
        sys.exit(1)
