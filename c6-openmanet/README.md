# Experimental XIAO ESP32-C6 OpenMANET port

XIAO ESP32-C6 with the Wio MM6108 joins an existing encrypted 802.11s mesh,
carries BATMAN_V, obtains upstream IPv4 DHCP, and serves a WPA2 2.4 GHz client
AP through NAPT. This is a separate Rimba-based application; it does not replace
the bridge examples elsewhere in this repository or require gateway changes.

## Status and limits

On the original C6, encrypted ESTAB at both endpoints, BATMAN neighbor/originator
visibility, DHCP, and gateway ICMP passed (20/20 replies in one follow-up).
Automatic boot, persistent USB pause, reset recovery and AP visibility/association
were verified. A Wi-Fi client also completed browser downloads and an email upload through the bridge. Full-size
and multicast traffic, complete PMF/BIP parity, and independent on-air byte parity
remain unverified. No spare monitor radio was available; the production gateway
was not repurposed as a sniffer. Host parser/BIP tests use primitive test doubles
and do not independently validate cryptography.

The port defaults to mesh ID `R-Mesh`, US S1G channel 26 and legacy SAE. The bootstrap peer is set in `app_main.c`. The client AP uses Wi-Fi channel 6 and supports up to four clients.

## Web configuration

Connect to the C6’s saved Wi-Fi AP and open [http://192.168.4.1](http://192.168.4.1). The page offers English, Español and 中文. Set the HaLow mesh name and passphrase, client AP name and passphrase, and HaLow country code. The width and channel dropdowns use the selected country’s regulatory channel list. Select the operating width first, then the gateway channel and center frequency. The primary width is 1 MHz at index 0. The tested US gateway uses operating channel 26 at 915 MHz with 2 MHz bandwidth. Blank passphrase fields preserve the saved values.

**Save and restart** writes the settings to NVS and reboots the bridge. Reconnect using the saved AP credentials. The local page is available while the bridge waits for upstream DHCP. On the tested C6, the firmware reported the AP and HTTP server running within one second of boot, and an upstream lease at 77 seconds. A subsequent bench test reproduced a startup watchdog stall after a software restart. Web saves now use a short timer wake. The AP returned and a Wi-Fi client reconnected within 29 seconds in the validation run.

### Local page works but internet is unavailable

The AP can accept clients before the mesh has an upstream lease. On the serial console, check `Upstream IP`, gateway, `Upstream DNS`, and `AP DHCP DNS`. In one post-save run a client was connected while the upstream address and DNS were still zero after two minutes. A later reading showed an upstream address, default route, and DNS. If a client joined early and still cannot resolve names after those values appear, reconnect it to refresh its DHCP settings. End-to-end internet recovery on that client still needs confirmation.

## Sources and layout

`prepare.sh` reconstructs a new checkout from:

| Source | Pinned revision |
| --- | --- |
| [teapotlaboratories/rimba](https://github.com/teapotlaboratories/rimba) | `bd296b5f4e18c96ba954d13888431290d49f2f57` |
| [teapotlaboratories/mm-esp32-halow](https://github.com/teapotlaboratories/mm-esp32-halow) | `b9907a948a63acd55e525a3dd3348c6806994dfc` |
| [MorseMicro/morse-firmware](https://github.com/MorseMicro/morse-firmware) | `fd41e1cffa7ab3cda88503f37e1cb05a3098be31` |

`patches/halow-c6-mesh.patch` contains the explicit halow changes, including the
new channel header. `overlay/` adds the application, board settings, code maps
and host regressions. BATMAN sources retain their `0BSD OR GPL-3.0-or-later`
headers and originate from Digitalhour/ESP32-openmanet-experment revision
`2fe3ce89d4a787ad2b5d41c2729f283b0edcbf2b`. See
`overlay/docs/mesh-ap/c6-openmanet-code-map.md` in this bundle (or
`docs/mesh-ap/c6-openmanet-code-map.md` in a prepared checkout) for provenance,
reference mappings and deliberate differences. Upstream licenses and file
headers continue to apply; this bundle does not relicense those sources.

## Prepare and build

Requires Bash, Git, make, a C compiler/Python for host tests, and an installed
ESP-IDF **5.5.4** with its ESP32-C6 toolchain and Python environment. Preparation
downloads upstream source and Morse firmware; build output stays in the new
checkout. No ESP-IDF submodule download is required when using an external IDF.

```bash
bash c6-openmanet/prepare.sh /absolute/path/to/new-c6-checkout
source /path/to/esp-idf/export.sh
export C6_MESH_CREDENTIALS=/absolute/path/to/private-credentials
# Create mesh_credentials.h in that private directory, using the example.
bash /absolute/path/to/new-c6-checkout/tools/build-c6-port.sh build
```

The private header must define `C6_MESH_PASSWORD` as a C string (1–63 bytes).
Never commit it. The example deliberately fails compilation until configured.
Firmware binaries contain the mesh credential and must also stay private.
The wrapper invokes `make APP=c6-openmanet BOARD=xiao-c6-wio`; the board overlay
supplies the MM6108 pins, country and firmware/BCF selection. Do not bypass it
with a bare `idf.py build`.

## AP credentials and flashing

On first boot the application reads `ap_ssid` and `ap_pass` from the `bridge` NVS namespace. Provision these with your existing bridge firmware before switching applications. The AP requires a valid saved passphrase of 8–63 bytes. The current firmware loads previous `web_cfg_v1` settings and writes `web_cfg_v2` on save to persist the selected channel.
Review partition compatibility and preserve the original flash/NVS before
flashing; a fresh chip needs provisioning. Do not erase flash to troubleshoot
AP visibility, because that deletes saved credentials.

Board pins: reset 1, wake 8, busy 9, IRQ 2, CS 21, SCK 19, MISO 20, MOSI 18.
Native Wi-Fi selects the built-in antenna with GPIO3/GPIO14 low.
Resolve the intended device through `/dev/serial/by-id/` each time, then flash
only that device:

```bash
export PORT=/dev/serial/by-id/YOUR_C6_DEVICE
bash /absolute/path/to/new-c6-checkout/tools/build-c6-port.sh flash
```

Normal boot starts mesh/AP automatically. A newline-terminated USB `stop`
command stops the radios and persists a pause across resets. USB `start` clears
the pause and starts normal operation. `crypto`, `probe`, and `peer` are
diagnostic starts from paused state and retain the pause across interruption.
`probe` transmits on the isolated diagnostic mesh/channel 10; it is not a
radio-free check. Opening/resetting the USB console can interrupt service.

## Host verification

Run from the prepared checkout; these commands do not access hardware:

```bash
python tools/test-c6-ampe-receive.py
python tools/test-c6-hwmp-leaf.py
python tools/test-c6-bip-receive.py
python tools/test-c6-startup-policy.py
```

The channel comparison also requires a Morse Linux driver checkout at revision
`7f95fe37750a09259b4d2988a9cf22df60f76fdf`:

```bash
export MORSE_DRIVER_REFERENCE=/absolute/path/to/morse-driver
python tools/test-c6-channel-encoding.py
```

Successful builds and host tests do not establish complete PMF or on-air parity.
Keep those gaps explicit when evaluating this experimental port.

## December 13 bench checkpoint

The tested board used `CONFIG_MM_RESET_N=0` and a 40 MHz SPI clock. The board overlay defaults to reset GPIO1. Select the reset pin that matches your wiring before building. Both optional SPI diagnostics were disabled on the tested build.

The bridge starts DHCP when BATMAN learns a route, with a five-second discovery fallback. In this earlier firmware checkpoint, the Wi-Fi AP started after the upstream lease arrived. One run obtained a lease 39 seconds after boot. On another boot the AP appeared after 115 seconds.

A client completed downloads and an email upload. Ookla completed over a VPN but repeatedly failed on the direct path. A separate serial capture recorded radio sends taking up to one second for 86-byte frames and a 366 ms receive-side mesh lock wait. The cause of the speed-test failure remains under investigation.
