<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Animula Alonzo Board Guide

Hardware and protocol reference for the Alonzo board (`STM32F411RE` + `FR8016HA`
BLE co-processor + microSD/TF card).

## LED state table

| LED state | Owner | Meaning | Action / notes |
| --- | --- | --- | --- |
| White steady | STM32 ROM | ROM DFU White Mode (`PA15`) | Strictly reserved for `dfu-util`; firmware refuses `(led 'white #t)` |
| Green steady | Bootloader / early boot | Power-on and TF card mount | Instant feedback before update check or USB enumeration |
| Red fast blink | Bootloader | Erasing or programming STM32 flash (`firmware.bin`) or FR8016HA flash (`ble.bin`) | Pure red only (green is forced off before flashing starts) |
| Red slow blink (~1 Hz) | Bootloader | FR8016HA SWD word-by-word read-back verification (`fr_verify`, ~10-15 s) | **Do not unplug until green breathing starts** |
| Red steady | Bootloader | Fatal error loop (`error_loop`) | Check serial console; no valid app or unrecoverable `firmware.bin` error |
| Red smooth pulse (~0.96 s) | Firmware | Boot Scheme program returned an error, or SW3 USB Disk boot failed | Inspect console output over USB or BLE |
| Green smooth breathing (4.0 s) | Firmware | Normal runtime ready | USB CDC ACM and BLE advertising are active |
| Amber smooth breathing (4.0 s, R:G = 3:1) | Firmware | USB Mass Storage Disk Mode | Host owns the TF card exclusively; FatFs is unmounted |
| Blue smooth breathing (4.0 s) | Firmware | BLE connected in normal runtime | Restores green breathing on disconnect, or stays amber in USB Disk Mode |

### Why unplugging during red slow blink re-flashes

The Maker Bootloader deletes `/SD:/ble.bin` and `/SD:/FR8010H.FLM` only **after**
`fr_verify` passes, `fr_power_cycle()` finishes, and USART2 is restored. If power
is cut during the ~1 Hz red slow blink, both staged files remain on the TF card
and the next boot retries the BLE update cleanly. Wait for green breathing
before disconnecting power.

## Bootloader update rules

- **Ordering**: `/SD:/firmware.bin` always runs before `/SD:/ble.bin` +
  `/SD:/FR8010H.FLM`.
- **Missing TF card**: skipped without halting so the board still boots the
  existing application.
- **BLE failure quarantine**: if `fr8016_update()` fails, `/SD:/ble.bin` is
  renamed to `/SD:/ble.err` and the reason is written to `/SD:/ble.log`, so the
  board still boots into USB firmware instead of looping.
- **SWD safety**: the FR8016HA keeps `PC6/PC7` as SWD for 400 ms after reset
  before remuxing to `UART1`. After flashing, the bootloader cold power-cycles
  the FR8016HA via `PB2` so `C_DEBUGEN` is cleared before normal boot.

## USB Disk Mode

- **At boot**: hold `SW3` (`BTN_0` / `PA1`) while powering on to enter USB
  Mass Storage Disk Mode directly (amber breathing).
- **At runtime**: run `(usb-disk #t)` to unmount FatFs and re-enumerate with
  PID `0x0101` (CDC ACM + MSC LUN `"SD"`). Run `(usb-disk #f)` to return to
  PID `0x0100` (CDC ACM only) and restore blue (if BLE connected) or green
  breathing.
- FatFs commands (`ls`, `boot`, `rm`, `cat`, `run "f.lef"`) and SD/firmware
  transfers are rejected while USB Disk Mode is active.

## Open Animula Link BLE protocol

Any third-party or community board advertising the open Animula Link primary
128-bit Service UUID is automatically discovered by `animula-cli`:

- **Service UUID**: `a1000001-414e-494d-554c-410000000001` (`414e494d554c41` =
  ASCII `"ANIMULA"`)

| Characteristic | UUID | Properties |
| --- | --- | --- |
| Console TX | `a1000002-414e-494d-554c-410000000001` | Notify |
| Console RX | `a1000003-414e-494d-554c-410000000001` | Write, Write No Resp |
| Transfer | `a1000004-414e-494d-554c-410000000001` | Write, Write No Resp, Notify |
| Device Info | `a1000005-414e-494d-554c-410000000001` | Read |

### Discovery and multi-device `connect`

- `tools/animula_ble.c` matches strictly by Service UUID
  `a1000001-414e-494d-554c-410000000001` (no device-name heuristic).
- `./build/animula-cli scan` lists all visible Animula Link devices with MAC,
  name, RSSI, and connection state.
- `./build/animula-cli connect` auto-connects only when **exactly one**
  Animula Link device is visible; if two or more are visible, it refuses and
  prints the list so you can specify an explicit address or unique name.
- `./build/animula-cli connect <ADDR|NAME>` connects directly to the selected
  node.

### Unified `0xA1 0x5A` wire frame format

Shared by USB CDC ACM and the FR8016HA `UART1` <-> STM32 `USART2` bridge:

```text
[0]      0xA1   magic byte 0
[1]      0x5A   magic byte 1
[2]      TYPE   frame type
[3]      SEQ    sequence number (u8)
[4..5]   LEN    little-endian payload length (0..240)
[6..]    DATA   payload (LEN bytes)
[6+LEN]  CRC16  little-endian CCITT-FALSE over TYPE || SEQ || LEN || DATA
```

| Type | Name | Direction | Meaning |
| --- | --- | --- | --- |
| `0x01` | `CONSOLE_TX` | Device -> Host | Framed console output chunk |
| `0x02` | `CONSOLE_RX` | Host -> Device | Framed listener command or text |
| `0x03` | `LINK_STATE` | FR8016 -> STM32 | 1-byte BLE state (`0` = disconnected, `1` = connected) driving the blue breathing LED |
| `0x10` | `XFER_BEGIN` | Host -> Device | Start transfer (`LEF_SD`, `FIRMWARE`, `LEF_RAM`) |
| `0x11` | `XFER_DATA` | Host -> Device | Sequential chunk (`offset` + bytes) |
| `0x12` | `XFER_END` | Host -> Device | Final CRC32 check and commit/execute |
| `0x13` | `XFER_ABORT` | Host -> Device | Abort active transfer and clean up |
| `0x80` | `ACK` | Device -> Host | `[ref_seq, status]` success |
| `0x81` | `NAK` | Device -> Host | `[ref_seq, status]` error |

## Formal verification

State-machine and protocol invariants are checked with Writ + Z3 under
[`verify/writ/README.md`](../verify/writ/README.md) (`make writ`).
