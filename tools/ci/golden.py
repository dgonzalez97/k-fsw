#!/usr/bin/env python3
"""Build and check the recovery composition and its devicetree size limit."""

import argparse
import os
import pathlib
import pickle
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
WORKSPACE = REPO.parent
PROFILES = REPO / "config/profiles"
REQUIRED = {
    "KFSW_CSP": "recovery must remain reachable over comms",
    "KFSW_FWU": "recovery must accept a replacement firmware image",
    "KFSW_FWU_LITE": "recovery must provide the lite update path",
    "KFSW_PARAM": "operators must be able to inspect recovery parameters",
    "KFSW_GOLDEN_IMAGE": "the image must identify itself as recovery in @BOOT",
    "KFSW_LOG_REMOTE": "a failed recovery upload must be diagnosable from the ground",
}
FORBIDDEN = {
    "KFSW_GOLDEN_UPDATE": "Golden must never replace itself",
    "KFSW_PARAM_PERSISTENCE": "persistent state must not prevent recovery",
    "KFSW_CSP_HMAC_REQUIRE": "authentication must not lock operators out of recovery",
    "KFSW_DEBUG_SHELL": "recovery is commanded over CSP; there is no shell in orbit",
    "SHELL": "recovery is commanded over CSP; there is no shell in orbit",
    "MCUBOOT_SHELL": "recovery does not administer the bootloader locally",
}


def read_config(path):
    return dict(
        line.split("=", 1)
        for line in path.read_text().splitlines()
        if line.startswith("CONFIG_") and "=" in line
    )


def ground_watchdog_timeout(path):
    config = read_config(path)
    if config.get("CONFIG_KFSW_GNDWDT") != "y":
        raise ValueError(f"{path}: CONFIG_KFSW_GNDWDT must be enabled")
    value = config.get("CONFIG_KFSW_GNDWDT_TIMEOUT_S", "")
    if not value.isdecimal() or int(value) == 0:
        raise ValueError(f"{path}: missing or invalid CONFIG_KFSW_GNDWDT_TIMEOUT_S")
    return int(value)


def check_config(path, board=None):
    config = read_config(path)
    failures = []
    required = {**REQUIRED, **BOARD_REQUIRED.get(board, {})}
    forbidden = {**FORBIDDEN, **BOARD_FORBIDDEN.get(board, {})}
    for rules, expected in ((required, "y"), (forbidden, "n")):
        for symbol, reason in rules.items():
            value = config.get(f"CONFIG_{symbol}", "n")
            if value != expected:
                failures.append(f"CONFIG_{symbol}={value}, expected {expected}: {reason}")

    if board == "nucleo_f746zg" and config.get("CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS") != "0":
        failures.append("CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS must be 0 in recovery")
    if board == "nucleo_l496zg":
        value = config.get("CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS")
        if value != "1":
            failures.append(f"CONFIG_KFSW_FWU_SLOT_OFFSET_SECTORS={value}, expected 1")
        for symbol, expected in (("KFSW_HEALTH_SUPERVISOR_PRIORITY", "1"),
                                 ("SYSTEM_WORKQUEUE_PRIORITY", "2"),
                                 ("MAIN_THREAD_PRIORITY", "3")):
            if config.get(f"CONFIG_{symbol}") != expected:
                failures.append(f"CONFIG_{symbol} must be {expected} for startup supervision")
    return failures


def check_fwu_linkage(elf):
    symbol = "kfsw_fwu_lite_server_start"
    symbols = subprocess.check_output(
        ["nm", "--defined-only", "--format=posix", str(elf)], text=True
    )
    if not any(line.split()[:2] in ([symbol, "T"], [symbol, "t"])
               for line in symbols.splitlines()):
        return [f"{symbol} must be linked into the Golden image as executable code"]
    return []


def check_reset_note(elf, region):
    """The flight image leaves the note; Golden finds it only at the shared address."""
    if region is None:
        return ["kfsw,lastwords-ram must name the RAM that holds the reset note"]
    symbols = subprocess.check_output(
        ["nm", "--defined-only", "--format=posix", str(elf)], text=True
    )
    addresses = [int(line.split()[2], 16) for line in symbols.splitlines()
                 if line.split()[0] == "record"]
    if addresses != [region.regs[0].addr]:
        found = ", ".join(f"{address:#x}" for address in addresses) or "nowhere"
        return [f"the reset note is at {found}, expected {region.regs[0].addr:#x}"]
    return []


def check(build, partition_label, board=None):
    zephyr = build / "app/zephyr"
    failures = check_config(zephyr / ".config", board)
    sys.path.insert(0, str(WORKSPACE / "zephyr/scripts/dts/python-devicetree/src"))
    with (zephyr / "edt.pickle").open("rb") as stream:
        edt = pickle.load(stream)
    partition = edt.label2node[partition_label]
    limit = partition.regs[0].size
    if limit is None or limit <= 0:
        raise ValueError("golden partition has no positive devicetree size")
    size = (zephyr / "zephyr.signed.bin").stat().st_size
    print(f"signed image {size} bytes, recovery partition {limit} bytes,", end=" ")
    if size > limit:
        failures.append(
            f"image exceeds golden partition by {size - limit} bytes: "
            "the complete recovery image must fit where it is stored"
        )
    if board == "nucleo_l496zg":
        import struct

        failures.extend(check_fwu_linkage(zephyr / "zephyr.elf"))
        image = (zephyr / "zephyr.signed.bin").read_bytes()
        header_size = struct.unpack_from("<H", image, 8)[0]
        body_size = struct.unpack_from("<I", image, 12)[0]
        reset = struct.unpack_from("<I", image, header_size + 4)[0]
        start = 0x08000000 + partition.regs[0].addr
        # The bound the MCUboot hook applies: a thumb address inside the image
        # body, not merely inside the partition (header and tail excluded).
        body_start = start + header_size
        if not (reset & 1 and body_start <= (reset & ~1) < body_start + body_size):
            failures.append(f"reset vector {reset:#x} is outside the Golden image body")
        if edt.chosen_node("zephyr,code-partition") != partition:
            failures.append("Golden must link to its own code partition")
        failures.extend(check_reset_note(zephyr / "zephyr.elf",
                                         edt.chosen_node("kfsw,lastwords-ram")))
    if failures:
        print("rejected")
        for failure in failures:
            print(f"  {failure}")
        return 1
    print("composition and partition fit")
    return 0


# Per-board additions: NUCLEO Golden runs startup supervision (B013); the F746
# recovery prototype stays health-disabled as regression coverage.
BOARD_REQUIRED = {
    "nucleo_f746zg": {
        "KFSW_STORAGE_ZMS_DISK": "FTP uses the shared ZMS disk",
        "KFSW_STORAGE_ZMS": "boot records share the mounted ZMS owner",
        "KFSW_BOOT_STORE": "ground can refill the durable budget",
        "KFSW_STORAGE": "FTP requires mounted storage",
        "KFSW_FTP": "F746 recovery provides standard FTP",
        "KFSW_FWU_STANDARD": "FTP uploads target A",
        "KFSW_FWU_FILES": "operators can read back physical slots",
        "KFSW_FWU_RECOVERY": "Golden writes A only",
        "KFSW_COMMAND": "operators can reboot after an upload",
        "KFSW_COMMAND_CSP": "reboot commands remain reachable over CSP",
        "KFSW_FWU_LITE_CSP": "lite remains available",
        "KFSW_CSP_CAN": "recovery retains CAN",
        "KFSW_CSP_KISS_UART": "recovery retains KISS",
    },
    "nucleo_l496zg": {
        "KFSW_FWU_MCUBOOT": "recovery must stage MCUboot images",
        "KFSW_FWU_LITE_CSP": "recovery must include the lite CSP consumer",
        "KFSW_HEALTH": "a recovery image that hangs while starting must reset",
        "KFSW_CSP_CAN": "recovery must retain the CAN link",
        "KFSW_CSP_KISS_UART": "recovery must retain the KISS link",
        "KFSW_BOOT_STORE": "ground must be able to refill the retained flight budget",
        "KFSW_LASTWORDS": "recovery must report why the flight image restarted",
        "KFSW_APP_STARTUP_SUPERVISION": "startup stages must be timed in recovery too",
        "KFSW_HEALTH_QUEUE_HEARTBEAT": "a stalled system workqueue must be diagnosed",
        "KFSW_GNDWDT": "the ground watchdog stays separate from health",
    },
}
BOARD_FORBIDDEN = {
    "nucleo_f746zg": {
        "KFSW_FWU_MCUBOOT": "firmware loader does not swap",
        "KFSW_GOLDEN": "Golden cannot install itself",
        "KFSW_SCRUB": "swap geometry does not apply",
        "KFSW_BOOT_BUDGET": "Golden never schedules stable refill",
        "KFSW_BOOT_CONFIRM_AT_START": "Golden never confirms A",
    },
    "nucleo_l496zg": {
        "KFSW_STORAGE": "L496 recovery must work without a filesystem",
        "KFSW_FTP": "L496 recovery uses lite",
        "KFSW_CSP_LIVENESS": "the CSP probe stays off in recovery",
        "KFSW_BOOT_BUDGET": "Golden must never schedule its own stable refill",
        "KFSW_HEALTH_TIMING": "timing capture is a bench tool, not flight code",
        "KFSW_BOOT_CONFIRM_AT_START": "Golden must never confirm slot0",
    },
}


RECOVERY = {
    "nucleo_l496zg": {
        "confs": ("nucleo-mcuboot.conf", "nucleo-golden.conf"),
        "overlays": ("nucleo-mcuboot-flash.overlay", "nucleo-mcuboot.overlay",
                     "nucleo-mcuboot-fwu.overlay", "nucleo-can.overlay",
                     "nucleo-golden.overlay"),
        "mcuboot_overlays": ("nucleo-mcuboot-flash.overlay",),
        "partition": "kfsw_golden_partition",
        "cmake_args": "",
    },
    # Firmware-loader mode and its retained entrance are sysbuild settings.
    "nucleo_f746zg": {
        "confs": ("f746-uart.conf", "f746-can.conf", "f746-minimal.conf",
                  "f746-golden.conf", "f746-zms-storage.conf",
                  "f746-boot-budget.conf", "f746-golden-upload.conf"),
        "overlays": ("f746-uart.overlay", "f746-can.overlay",
                     "f746-recovery-flash.overlay", "f746-golden-upload.overlay",
                     "f746-boot-mode.overlay"),
        "mcuboot_overlays": ("f746-recovery-flash.overlay", "f746-boot-mode.overlay"),
        "partition": "slot1_partition",
        "cmake_args": ("-DSB_CONFIG_MCUBOOT_MODE_FIRMWARE_UPDATER=y "
                       "-DSB_CONFIG_MCUBOOT_MODE_FIRMWARE_UPDATER_BOOT_MODE_ENTRANCE=y "
                       f"-Dmcuboot_EXTRA_CONF_FILE={PROFILES}/f746-mcuboot.conf;{PROFILES}/f746-boot-budget.conf"),
    },
}


def build_and_check(board, recipe, key, build, extra_conf=()):
    env = os.environ.copy()
    env.update(
        KFSW_SYSBUILD="1", KFSW_PRISTINE="always", KFSW_BUILD_DIR=str(build),
        KFSW_MCUBOOT_KEY=str(key.resolve()),
        KFSW_EXTRA_CONF_FILE=";".join(
            [str(PROFILES / name) for name in recipe["confs"]] +
            [str(path.resolve()) for path in extra_conf]),
        KFSW_EXTRA_DTC_OVERLAY_FILE=";".join(
            str(PROFILES / name) for name in recipe["overlays"]),
        KFSW_MCUBOOT_DTC_OVERLAY_FILE=";".join(
            str(PROFILES / name) for name in recipe["mcuboot_overlays"]),
    )
    if recipe["cmake_args"]:
        env["KFSW_CMAKE_ARGS"] = recipe["cmake_args"]
    build.parent.mkdir(parents=True, exist_ok=True)
    log = build.with_name(build.name + ".log")
    with log.open("w") as stream:
        result = subprocess.run(["bash", str(REPO / "tools/build.sh"), board],
                                env=env, stdout=stream, stderr=subprocess.STDOUT)
    if result.returncode:
        print(f"GOLDEN {board}: FAIL - build exited {result.returncode}; see {log}")
        return 1
    print(f"GOLDEN {board}:", end=" ")
    return check(build, recipe["partition"], board)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--board", choices=sorted(RECOVERY), action="append",
                        help="only this board; repeatable, default every board")
    parser.add_argument("--build-dir", type=pathlib.Path,
                        default=pathlib.Path(os.environ.get("KFSW_OUTPUT_ROOT",
                                                            WORKSPACE / "build")))
    parser.add_argument("--extra-conf", type=pathlib.Path, action="append", default=[])
    args = parser.parse_args()
    for path in args.extra_conf:
        if not path.is_file():
            raise ValueError(f"Missing additional configuration fragment: {path}")
    # Recovery is the last resort, so this gate may not pass without verifying.
    # MCUboot's own development key is in the tree and is enough to prove the
    # composition signs and fits; a release key only changes who signed it.
    candidates = [pathlib.Path(os.environ[name]).expanduser()
                  for name in ("KFSW_MCUBOOT_KEY",) if name in os.environ]
    candidates += [pathlib.Path("~/.config/kfsw/mcuboot-signing-key.pem").expanduser(),
                   WORKSPACE / "bootloader/mcuboot/root-ec-p256.pem"]
    key = next((path for path in candidates
                if path.is_file() and os.access(path, os.R_OK)), None)
    if key is None:
        print("GOLDEN: FAIL - no readable signing key; tried "
              + ", ".join(str(path) for path in candidates))
        return 1

    failures = 0
    for board in (args.board or sorted(RECOVERY)):
        build = (args.build_dir / f"ci-golden-{board}").resolve()
        result = build_and_check(board, RECOVERY[board], key, build, args.extra_conf)
        failures += result
        if result or board != "nucleo_l496zg":
            continue
        flight = args.build_dir / board / "zephyr/.config"
        # A standalone --board build may have no flight companion. CI builds it first.
        if args.board and not flight.exists():
            print(f"GOLDEN {board}: ground watchdog comparison NOT RUN - missing {flight}")
            continue
        expected = ground_watchdog_timeout(flight)
        actual = ground_watchdog_timeout(build / "app/zephyr/.config")
        if actual != expected:
            raise ValueError(f"{board}: CONFIG_KFSW_GNDWDT_TIMEOUT_S flight={expected} Golden={actual}")
        print(f"GOLDEN {board}: flight and recovery ground watchdog default {actual} s")
    if failures:
        print(f"GOLDEN RESULT: FAIL - {failures} recovery composition(s) rejected")
        return 1
    print("GOLDEN RESULT: PASS - every recovery composition builds and fits")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, ImportError, pickle.UnpicklingError) as error:
        sys.exit(f"GOLDEN: FAIL - {error}")
