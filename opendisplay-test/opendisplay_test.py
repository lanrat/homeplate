#!/usr/bin/env python3
"""
Push an image to a HomePlate device running the OpenDisplay activity, over
WiFi LAN (default) or BLE, without a Home Assistant setup.

The script drives the device with py-opendisplay's own client
(OpenDisplayDevice over its TCP/LAN or BLE transport) — the same code Home
Assistant's OpenDisplay integration uses. It reads the device's config,
firmware version and identity, prints what it found, then fits, dithers and
uploads the image. If this script works, a real controller should too.

Usage:
  ./opendisplay_test.py inkplate10.png
  ./opendisplay_test.py inkplate10.png --ip 192.168.1.42
  ./opendisplay_test.py inkplate10.png --port 2446 --uncompressed
  ./opendisplay_test.py inkplate10.png --transport ble
  ./opendisplay_test.py inkplate10.png --transport ble --mac AA:BB:CC:DD:EE:FF
  ./opendisplay_test.py --discover
"""

import argparse
import asyncio
import logging
import sys
import time
from pathlib import Path

from PIL import Image

from opendisplay import OpenDisplayDevice
from opendisplay.exceptions import (
    OpenDisplayConnectionError,
    OpenDisplayError,
    OpenDisplayTimeoutError,
)
from opendisplay.models.enums import FitMode
from opendisplay.protocol.config_serializer import calculate_config_crc

DEFAULT_HOST = "homeplate.local"
DEFAULT_PORT = 2446


def log(msg: str) -> None:
    ts = time.strftime("%H:%M:%S")
    print(f"[{ts}] {msg}", flush=True)


# ---------------------------------------------------------------------------
# Discovery
# ---------------------------------------------------------------------------

async def discover(scan_seconds: float) -> int:
    """List OpenDisplay devices advertising on the LAN and their TXT records.

    Checks the records the protocol requires of every LAN device: mac (the
    device's BLE address) and tls.
    """
    # Imported here so an upload does not need the optional zeroconf package.
    from opendisplay.discovery_ip import discover_ip_devices

    log(f"browsing _opendisplay._tcp for {scan_seconds:g}s "
        "(the device must be awake and listening)")
    try:
        devices = await discover_ip_devices(scan_seconds)
    except RuntimeError as e:  # zeroconf not installed
        raise SystemExit(str(e)) from e
    if not devices:
        log("no devices found")
        return 1
    problems = 0
    for name, d in devices.items():
        log(f"{name}: {d.host}:{d.port}")
        log(f"   mac={d.mac} tls={int(d.tls)} fw={d.fw} cm={d.cm} msd={d.msd}")
        if not d.mac:
            log("   PROBLEM: no mac TXT record (required)")
            problems += 1
        if d.tls:
            log("   PROBLEM: tls=1, but HomePlate serves plaintext only")
            problems += 1
    return 1 if problems else 0


# ---------------------------------------------------------------------------
# Connect
# ---------------------------------------------------------------------------

async def ble_pick_mac(scan_timeout: float) -> str:
    """Scan for advertising OpenDisplay devices and return the chosen MAC.

    Filtering is by manufacturer ID 0x2446 (the OpenDisplay company ID the
    device embeds in its BLE advertisement), NOT by device name — the name
    is just a user-facing label and isn't load-bearing for discovery.

    Behavior by match count:
      0 → SystemExit with hint to extend the scan window or wake the device
      1 → auto-select, log and return the MAC
      N → list all matches with `--mac` snippets, SystemExit(2) so the
          user picks one explicitly. Silently picking the strongest RSSI
          would target the wrong device in a multi-Inkplate household.
    """
    # Imported here so the WiFi path never touches the Bluetooth stack.
    from opendisplay.discovery import discover_devices_with_adv

    log(f"scanning for OpenDisplay BLE devices ({int(scan_timeout)}s)...")
    found = await discover_devices_with_adv(timeout=scan_timeout)
    if not found:
        raise SystemExit(
            "no OpenDisplay BLE devices found. Confirm the device is in its "
            "OpenDisplay listen window, then retry with a larger --scan-timeout.")
    if len(found) == 1:
        name, (mac, _) = next(iter(found.items()))
        log(f"auto-selected {name} @ {mac}")
        return mac
    print("multiple OpenDisplay devices found; re-run with --mac:", file=sys.stderr)
    for name, (mac, _) in sorted(found.items()):
        print(f"  --mac {mac}   # {name}", file=sys.stderr)
    raise SystemExit(2)


async def connect_ble(mac: str, scan_timeout: float) -> OpenDisplayDevice:
    """Connect to `mac` over BLE GATT. Returns an entered OpenDisplayDevice
    with the device config already read; the caller must exit it."""
    log(f"connecting BLE to {mac} ...")
    dev = OpenDisplayDevice(mac_address=mac, discovery_timeout=scan_timeout)
    try:
        await dev.__aenter__()
    except OpenDisplayError as e:
        raise SystemExit(f"BLE connection failed: {type(e).__name__}: {e}") from e
    log("connected")
    return dev


async def connect(host: str, port: int, total_timeout: float) -> OpenDisplayDevice:
    """Retry until the device accepts a TCP connection or total_timeout elapses.

    HomePlate may be asleep when this script starts, then wake on schedule
    and listen for a short window. Returns an entered OpenDisplayDevice with
    the device config already read; the caller must exit it.
    """
    log(f"connecting to {host}:{port} (max wait {int(total_timeout)}s)")
    deadline = time.monotonic() + total_timeout
    attempt = 0
    last_err: Exception | None = None
    while time.monotonic() < deadline:
        attempt += 1
        dev = OpenDisplayDevice(host=host, port=port, timeout=5.0)
        try:
            await dev.__aenter__()
            log(f"connected on attempt {attempt}")
            return dev
        except (OpenDisplayConnectionError, OpenDisplayTimeoutError) as e:
            last_err = e
            remaining = int(deadline - time.monotonic())
            log(f"attempt {attempt} failed: {e} (retry, {remaining}s left)")
            await asyncio.sleep(2)
        except OpenDisplayError as e:
            # The device answered, but not with a config the client accepts.
            # Retrying will not help; re-run with -v for the frames involved.
            raise SystemExit(f"device answered but could not be read: "
                             f"{type(e).__name__}: {e}") from e
    raise SystemExit(f"device unreachable after {int(total_timeout)}s: {last_err}")


# ---------------------------------------------------------------------------
# What the device says about itself
# ---------------------------------------------------------------------------

async def report(dev: OpenDisplayDevice) -> int:
    """Print the device's config, version and identity. Returns a count of
    things that do not match what HomePlate is expected to report."""
    problems = 0

    def check(ok: bool, what: str) -> None:
        nonlocal problems
        if not ok:
            problems += 1
            log(f"   PROBLEM: {what}")

    cfg = dev.config
    display = cfg.displays[0]
    log(f"display: {dev.width}x{dev.height} {dev.color_scheme.name} "
        f"rotation={dev.rotation} "
        f"transmission_modes=0x{display.transmission_modes:02x} "
        f"partial_update={display.partial_update_support}")
    log(f"system: ic_type={cfg.system.ic_type} "
        f"communication_modes=0x{cfg.system.communication_modes:02x}")
    log(f"power: mode={cfg.power.power_mode} "
        f"capacity_estimator={cfg.power.capacity_estimator} "
        f"deep_sleep_time_seconds={cfg.power.deep_sleep_time_seconds}")
    m = cfg.manufacturer
    log(f"manufacturer: id={m.manufacturer_id} "
        f"firmware_flags=0x{m.firmware_flags:02x} "
        f"(third_party={m.third_party_flag} read_only={m.config_read_only})")
    check(m.third_party_flag, "firmware_flags does not mark third-party firmware")
    check(m.config_read_only, "firmware_flags does not mark the config read-only")

    raw = await dev._read_config_bytes()
    stored = int.from_bytes(raw[-2:], "little")
    computed = calculate_config_crc(raw[:-2])
    log(f"config container: {len(raw)} bytes, crc stored=0x{stored:04x} "
        f"computed=0x{computed:04x}")
    check(stored == computed, "config CRC does not match")

    fw = await dev.read_firmware_version()
    log(f"firmware: {fw['major']}.{fw['minor']}.{fw['patch']} ({fw['sha']})")
    check(fw["major"] >= 3, "third-party firmware must report major >= 3")

    ident = await dev.read_ident()
    log(f"identity: proto_minor={ident.proto_minor} "
        f"fw_target={getattr(ident.fw_target, 'name', ident.fw_target)} "
        f"displays={len(ident.displays)} board={ident.board!r}")
    check(ident.third_party, "READ_IDENT does not report fw_target THIRD_PARTY (0x80)")
    return problems


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image", nargs="?", help="Path to image file (PNG/JPG/etc.)")
    ap.add_argument("--transport", choices=("wifi", "ble"), default="wifi",
                    help="Transport to use (default: wifi). BLE requires bluetooth perms.")
    ap.add_argument("--mac", default=None,
                    help="BLE MAC (e.g. AA:BB:CC:DD:EE:FF). Omit to auto-scan.")
    ap.add_argument("--scan-timeout", type=float, default=8.0,
                    help="BLE scan window in seconds (default: 8).")
    ap.add_argument("--ip", "--host", default=DEFAULT_HOST,
                    help=f"HomePlate hostname or IP for WiFi (default: {DEFAULT_HOST})")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT,
                    help=f"OpenDisplay TCP port (default: {DEFAULT_PORT})")
    ap.add_argument("--wait", type=int, default=180,
                    help="Max seconds to wait for the WiFi device to come online "
                         "(default: 180)")
    ap.add_argument("--uncompressed", action="store_true",
                    help="Skip zlib compression (useful for diagnosing decompress issues)")
    ap.add_argument("--fit", choices=("contain", "cover", "stretch", "crop"), default="contain",
                    help="How to fit the source image to the panel when sizes differ. "
                         "contain = scale to fit, pad with white (default), "
                         "cover = scale to fill, crop overflow, "
                         "stretch = distort to exact size, "
                         "crop = no scale, center-crop at native resolution.")
    ap.add_argument("--info-only", action="store_true",
                    help="Read and print the device's config, version and identity, "
                         "then disconnect without uploading.")
    ap.add_argument("--discover", action="store_true",
                    help="Browse mDNS for OpenDisplay devices on the LAN, print their "
                         "TXT records and exit. Needs: pip install 'py-opendisplay[wifi]'")
    ap.add_argument("--discover-seconds", type=float, default=5.0,
                    help="How long --discover browses (default: 5)")
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="Show py-opendisplay's own log output")
    args = ap.parse_args()
    if not args.discover and not args.info_only and not args.image:
        ap.error("an image is required unless --discover or --info-only is given")
    return args


async def run(args: argparse.Namespace) -> int:
    if args.discover:
        return await discover(args.discover_seconds)

    image = None
    if not args.info_only:
        path = Path(args.image)
        if not path.exists():
            raise SystemExit(f"image not found: {path}")
        image = Image.open(path)
        log(f"loaded {path.name}: mode={image.mode} size={image.size}")

    if args.transport == "ble":
        mac = args.mac or await ble_pick_mac(args.scan_timeout)
        dev = await connect_ble(mac, args.scan_timeout)
    else:
        dev = await connect(args.ip, args.port, args.wait)
    try:
        problems = await report(dev)
        if image is not None:
            mode = "uncompressed" if args.uncompressed else "compressed (zlib)"
            log(f"uploading, {mode}, fit={args.fit}")
            started = time.monotonic()

            # Throttled progress reporter: the client calls this after every
            # DATA chunk (hundreds of times for a full image over BLE), so
            # rate-limit to once per 5% of total to keep the log readable.
            last_pct = -1

            def progress(sent: int, total: int) -> None:
                nonlocal last_pct
                pct = (sent * 100) // total if total else 0
                if pct >= last_pct + 5 or sent == total:
                    rate_kb = sent / max(0.001, time.monotonic() - started) / 1024
                    log(f"upload: {pct:3d}%  {sent}/{total} B  ({rate_kb:.1f} KB/s)")
                    last_pct = pct

            await dev.upload_image(image,
                                   compress=not args.uncompressed,
                                   fit=FitMode[args.fit.upper()],
                                   progress_callback=progress)
            log(f"device reported refresh done after {time.monotonic() - started:.1f}s")
    except OpenDisplayError as e:
        log(f"FAILED: {type(e).__name__}: {e}")
        return 1
    finally:
        await dev.__aexit__(None, None, None)
        log("connection closed")
    if problems:
        log(f"{problems} problem(s) in what the device reported — see above")
        return 1
    return 0


def main() -> int:
    args = parse_args()
    logging.basicConfig(level=logging.INFO if args.verbose else logging.WARNING,
                        format="    %(name)s: %(message)s")
    return asyncio.run(run(args))


if __name__ == "__main__":
    sys.exit(main())
