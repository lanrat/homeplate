# OpenDisplay Test Script

`opendisplay_test.py` pushes an image to a HomePlate running the OpenDisplay activity, over Wi-Fi (default) or BLE, without needing Home Assistant or any other controller. Useful for verifying the firmware end-to-end.

The script does not implement the protocol itself. It drives the device with [`py-opendisplay`](https://github.com/OpenDisplay/py-opendisplay)'s own client over its LAN or BLE transport — the same library Home Assistant's OpenDisplay integration uses — so a pass here means the firmware works with the real client, not just with this script.

## Setup

Requires Python 3.13+ (a py-opendisplay requirement):

```sh
python -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
```

## Usage

```sh
./opendisplay_test.py <image>                              # upload, format taken from the device
./opendisplay_test.py inkplate6-color.png --ip 192.168.1.42
./opendisplay_test.py inkplate10.png --uncompressed
./opendisplay_test.py inkplate10.png --wait 300
./opendisplay_test.py inkplate10.png --transport ble       # scan for the device over BLE
./opendisplay_test.py inkplate10.png --transport ble --mac AA:BB:CC:DD:EE:FF
./opendisplay_test.py --info-only                          # read the device, upload nothing
./opendisplay_test.py --discover                           # list devices found by mDNS
```

### Flags

| Flag | Default | Purpose |
| --- | --- | --- |
| `image` (positional) | — | Path to the source image. Any PIL-supported format. Fitted to the panel and dithered to the color scheme the device reports. Not needed with `--info-only` or `--discover`. |
| `--transport` | `wifi` | `wifi` connects over the LAN; `ble` over Bluetooth (needs the device's BLE transport enabled, and Bluetooth permission for the script). |
| `--mac` | scan | BLE address of the device. Omitted, the script scans and uses the only OpenDisplay device it finds; with several it lists them and stops. |
| `--scan-timeout` | `8` | BLE scan window in seconds. |
| `--ip` / `--host` | `homeplate.local` | Device hostname or IP, for Wi-Fi. With BLE enabled the device stops its mDNS responder during the listen window, so use the IP address. |
| `--port` | `2446` | OpenDisplay TCP port. Must match the device's `OpenDisplay Port` setting. |
| `--wait` | `180` | Max seconds to keep retrying the Wi-Fi connection while the device is asleep / not yet listening. |
| `--uncompressed` | off | Skip zlib compression — useful for isolating "is the framing right?" from "is decompression right?". |
| `--fit` | `contain` | How to fit the source image to the panel when sizes differ. `contain` scales to fit (pads with white), `cover` scales to fill (crops overflow), `stretch` distorts to exact size, `crop` doesn't scale (center-crops). |
| `--info-only` | off | Read and print the device's config, firmware version and identity, then disconnect without uploading. |
| `--discover` | off | Browse mDNS for OpenDisplay devices on the LAN, print each one's address and TXT records, and exit. Flags a device that is missing the required `mac` record. The device must be awake, in its listen window, and have its BLE transport off (it does not answer mDNS while BLE is up). |
| `--discover-seconds` | `5` | How long `--discover` browses. |
| `-v` / `--verbose` | off | Show py-opendisplay's own log output. |

## Image sizing

The script reads the panel's dimensions and color scheme from the device and has py-opendisplay fit and dither the source image to match — so you can hand it any image and it'll render. Adjust the fit strategy with `--fit`.

Two sample images are included:

- `inkplate10.png` — 1200×825 (Inkplate 10 / 10v2)
- `inkplate6-color.png` — 600×448 (Inkplate 6 COLOR)

## What success looks like

Before uploading, the script prints what the device reported and checks it against what HomePlate should say (third-party, read-only config, a valid config checksum, firmware major 3). Any mismatch is printed as a `PROBLEM:` line and makes the script exit non-zero.

```text
[02:40:49] loaded inkplate10.png: mode=1 size=(1200, 825)
[02:40:49] connecting to homeplate.local:2446 (max wait 180s)
[02:40:49] connected on attempt 1
[02:40:49] display: 1200x825 GRAYSCALE_16 rotation=0 transmission_modes=0x09 partial_update=0
[02:40:49] system: ic_type=9 communication_modes=0x04
[02:40:49] power: mode=1 capacity_estimator=1 deep_sleep_time_seconds=1200
[02:40:49] manufacturer: id=0 firmware_flags=0x03 (third_party=True read_only=True)
[02:40:49] config container: 133 bytes, crc stored=0x309c computed=0x309c
[02:40:49] firmware: 3.1.2 (1.2.6-3-gabc1234)
[02:40:49] identity: proto_minor=8 fw_target=THIRD_PARTY displays=1 board=None
[02:40:49] uploading, compressed (zlib), fit=contain
[02:40:50] device reported refresh done after 0.9s
[02:40:50] connection closed
```

On a real panel the refresh takes several seconds. Cross-check the device serial output (`pio device monitor -e <board>` from the repo root) — the `[OD]` lines should show the config read, the upload start and end, the decompression, and the render.

## Troubleshooting

- **"device unreachable after Ns"** — device is asleep past `--wait`, the firmware isn't running OpenDisplay activity, or `homeplate.local` does not resolve because the device's BLE transport is on (pass `--ip` with its address). Set Default Activity = `OpenDisplay` in the portal, and bump `--wait` to cover a full sleep cycle (default Sleep Minutes = 20 → `--wait 1300` to be safe).
- **"device answered but could not be read"** — the device accepted the connection but its config did not parse. The firmware and py-opendisplay disagree about the protocol; re-run with `-v` and compare against the device serial log. Firmware from before the protocol 2.9 update fails this way with py-opendisplay 8.x.
- **`FAILED: ...` during upload** — the device refused a step. The device serial log names the reason (`[OD] ... refusing`, `[OD] upload incomplete`, `[OD] decompress produced ...`).
- **Compressed path fails, uncompressed works** — re-run with `--uncompressed` to confirm the framing is fine, then check device serial for the decompress log line.
