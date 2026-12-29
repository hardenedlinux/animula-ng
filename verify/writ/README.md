<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Writ formal models for Alonzo

These [Writ](https://github.com/hardenedlinux/writ) specs form the third formal
verification layer in `animula-ng`, alongside CBMC and Frama-C Eva:

- **CBMC** (`verify/cbmc/`): bounded model checking of C parser and allocator code.
- **Frama-C Eva** (`verify/eva/`): abstract interpretation over the kernel-tier C VM core.
- **Writ + Z3** (`verify/writ/`): verification-only state-machine and protocol models
  for the Alonzo board lifecycle and the Animula Link wire/BLE protocol (no C codegen).

## Running

```sh
make writ
```

Or run `writ` directly:

```sh
writ check verify/writ/alonzo-lifecycle.wir verify/writ/animula-link.wir
writ verify verify/writ/alonzo-lifecycle.wir --summary
writ verify verify/writ/animula-link.wir --summary
writ uml verify/writ/alonzo-lifecycle.wir --format mermaid --diagram state
writ uml verify/writ/animula-link.wir --format mermaid --diagram state
```

## Latest verified results

| spec | obligations | proved | failed | unknown | solver |
| --- | ---: | ---: | ---: | ---: | --- |
| `verify/writ/alonzo-lifecycle.wir` | 617 | 617 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-link.wir` | 342 | 342 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-actor.wir` | 119 | 119 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-net.wir` | 429 | 429 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-file.wir` | 110 | 110 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-sdd.wir` | 145 | 145 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-pubsub.wir` | 493 | 493 | 0 | 0 | z3 5.5.0 |
| `verify/writ/animula-obg.wir` | 228 | 228 | 0 | 0 | z3 5.5.0 |

## Proved invariants and source mapping

### `alonzo-lifecycle.wir`

Models the STM32F411RE Maker Bootloader, FR8016HA BLE co-processor SWD update
path, ROM DFU White Mode, runtime USB/BLE states, and power-loss transitions.

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `white-led-strictly-dfu` | `WhiteSteady` LED iff `RomDfu` phase | `firmware/alonzo/src/main.c` (`handle_cmd_led`), `bootloader/src/main.c` | Mistaking runtime state for ROM DFU White Mode |
| `flashing-led-pure-red` | Erase/write/SWD attach/program phases drive `RedBlinkFast` only | `bootloader/src/update.c`, `bootloader/src/firmware_update.c`, `bootloader/src/fr8016/fr8016.c` | Mixed green/orange flicker during flashing |
| `verifying-led-red-slow` | `BleVerifying` drives `RedBlinkSlow` (~1 Hz) | `bootloader/src/fr8016/fr8016.c` (`fr_verify`) | Unclear verification progress leading to early unplug |
| `usb-disk-exclusive-tf` | `usb-disk-mode` implies `RuntimeUsbDisk`, unmounted FatFs, and `AmberBreath` | `firmware/alonzo/src/main.c` (`handle_cmd_usb_disk`), `firmware/alonzo/src/usb_mode.c` | Concurrent host MSC and firmware FatFs access corrupting the TF card |
| `runtime-no-swd-or-debug` | Runtime phases have SWD detached and `ble-debug-en` cleared | `bootloader/src/fr8016/fr8016.c` (`fr_power_cycle`, `fr_restore_usart2`) | FR8016HA left halted with `C_DEBUGEN` latched after SWD flash |
| `runtime-ble-keepalive` | Runtime phases keep BLE in `BleAdvertising` or `BleConnected` | `firmware/fr8016/proj_main.c` (`GAP_EVT_DISCONNECT`, `GAP_EVT_ADV_END`) | Silent BLE disappearance after disconnect or advertising timeout |
| `blue-led-only-when-ble-connected` | `BlueBreath` only during `RuntimeNormal` with `BleConnected` (enforced by `handle_cmd_led`) | `firmware/alonzo/src/main.c` (`handle_cmd_led`) | Misleading BLE-connected indicator or LED override in USB Disk Mode |
| `runtime-usb-and-usart2-safe` | Runtime preserves `PA12` USB AF10 and clears USART2 errors before IRQ enable | `firmware/alonzo/src/usb_mode.c` (`alonzo_usb_early_reset`), `firmware/alonzo/src/main.c` (`ble_rx_isr`, `ble_uart_enable_rx`) | Missing `/dev/ttyACM0` or `USART2` ORE/FE IRQ storm on cold boot |
| `ble-flashing-keeps-staged-files` | BLE SWD phases keep `ble.bin` and `FR8010H.FLM` on TF with `firmware.bin` absent and SWD attached | `bootloader/src/update.c`, `bootloader/src/fr8016/fr8016.c` | Premature unlink or wrong update ordering (`firmware.bin` must run first) |
| `fw-flashing-keeps-staged-file` | Firmware erase/write phases keep `firmware.bin` on TF with SWD detached | `bootloader/src/firmware_update.c` | Losing retry image on power loss or asserting SWD during STM32 flash |
| `ble-verified-only-in-verify` | `ble-verified` is only set inside `BleVerifying` | `bootloader/src/fr8016/fr8016.c` (`fr_verify`, `fr8016_update`) | Skipping read-back verification before unlinking BLE update files |
| `error-loop-solid-red` | `BootError` drives `RedSteady` with SWD detached | `bootloader/src/main.c` (`error_loop`) | Stuck debug state or ambiguous fatal-error LED |

### `animula-link.wir`

Models the `0xA1 0x5A` framed transfer engine (`g_xfer`) and host BLE discovery
and connection rules.

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `idle-no-leaked-resources` | `Idle` holds no file handle, temp file, RAM buffer, or target (`xfer_cleanup` on all `handle_xfer_begin` errors) | `firmware/alonzo/src/main.c` (`xfer_cleanup`, `handle_xfer_begin`) | Leaked FatFs handle, heap buffer, stale `total_size`, or `/SD:/_xfer.tmp` |
| `receiving-ram-resources` | Active RAM transfer holds RAM only, no TF handle, size `1..16384` B | `firmware/alonzo/src/main.c` (`handle_xfer_begin`) | Mixing RAM and TF transfer state or exceeding the 16 KiB RAM cap |
| `receiving-sd-resources` | Active SD/firmware transfer holds open temp file on mounted TF outside USB Disk Mode | `firmware/alonzo/src/main.c` (`handle_xfer_begin`, `handle_xfer_data`) | Writing staged files while USB MSC owns the TF card |
| `lef-size-cap` | Active `LefSd` and `LefRam` transfers stay at most `16384` B | `firmware/alonzo/src/ble_frame.h`, `firmware/alonzo/src/main.c` | Oversized `.lef` exhausting MCU RAM |
| `firmware-whitelist` | Active `Firmware` transfer targets only `firmware.bin`, `ble.bin`, or `FR8010H.FLM` | `firmware/alonzo/src/main.c` (`handle_xfer_begin`) | Arbitrary path overwrite via firmware upload kind |
| `usb-disk-excludes-tf-and-sd-xfer` | `usb-disk-mode` excludes mounted FatFs, open temp file, and `/SD:/_xfer.tmp` | `firmware/alonzo/src/main.c` (`handle_cmd_usb_disk`) | Racing host MSC against an active SD transfer |
| `only-animula-tag-connected` | Connected BLE nodes must advertise the open `ANIMULA` 128-bit Service UUID | `tools/animula_ble.c`, `firmware/fr8016/proj_main.c` | Connecting to unrelated BLE devices by name heuristic |
| `at-most-one-ble-connection` | Host CLI keeps at most one active BLE connection | `tools/animula-cli.in` (`open-ble-link`, `resolve-ble-target`) | Ambiguous multi-device auto-connect or duplicate active links |
| `app-queue-bounded` | `LinkAppQueue.q-count <= 8` (`FT_PUBSUB` `0x20`, orthogonal to `XferController`) | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c`, `firmware/alonzo/src/main.c` | Unbounded app-data queue starving REPL or transfer state |
| `app-queue-len-bounded` | `LinkAppQueue.last-len <= 240` bytes (`ALONZO_FRAME_MAX_PAYLOAD`) | `firmware/alonzo/src/ble_frame.h`, `core/prim.c` | Oversized pub/sub payload overrunning link frame buffer |

Note on `only-animula-tag-connected`: `tools/animula_ble.c` matches strictly on
the open `ANIMULA` Service UUID (`a1000001-414e-494d-554c-410000000001`) with no
name heuristic.

### `animula-net.wir`

Models the bounded TCP socket slot table and the HTTP/1.1 client and server
protocol phases.

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `sock-table-bounded` | At most 8 active sockets (matching `AN_ZEP_MAX_SOCKS`) | `vos/zephyr/vos_zephyr.c`, `vos/linux/vos_linux.c` | Unbounded socket descriptor allocation on constrained targets |
| `free-slot-clean` | `Free` slots hold no fd, listener flag, or leftover HTTP state | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c` | Stale HTTP phase or descriptor leaking into a reused slot |
| `active-slot-has-fd` | Every non-`Free` slot holds an active descriptor | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c` | Operating on an unallocated or closed socket slot |
| `listener-flag-exact` | `is-listener` is true iff `state` is `Listening` | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c` | Calling `accept` on a client socket or `recv`/`send` on a listener |
| `listener-never-http` | `Listening` sockets never carry active HTTP stream state | `laco/lib/animula/http.sld` (`http-serve-once`) | Parsing HTTP frames directly on a listening socket |
| `http-active-implies-connected` | Non-`HttpIdle` HTTP phases require `Connected` or `HalfClosed` | `laco/lib/animula/net.sld`, `laco/lib/animula/http.sld` | HTTP I/O on a `Free`, closed, or `Listening` socket |
| `body-read-bounded` | `body-read <= content-length`; zero when `has-content-length` is false | `laco/lib/animula/http.sld` (`%read-http-msg`, `%parse-nonneg-int`) | Unbounded body reads or mismatched `Content-Length` accounting |
| `done-body-complete` | Completed HTTP messages with `Content-Length` must satisfy `body-read = content-length` | `laco/lib/animula/http.sld` (`%read-http-msg`) | Returning a truncated half-body on premature EOF/timeout |

### `animula-file.wir`

Models the bounded VOS file descriptor table and R7RS-small buffered port state.

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `file-table-bounded` | At most 4 open file slots (matching `AN_ZEP_MAX_FILES`) | `vos/zephyr/vos_zephyr.c`, `vos/linux/vos_linux.c` | Unbounded file handle allocation on constrained targets |
| `free-file-clean` | `FileFree` slots hold no fd, EOF flag, or read-buffer bytes | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c`, `laco/lib/scheme/file.sld` | Stale EOF or buffered bytes leaking across reused slots |
| `open-file-has-fd` | Every non-`FileFree` port holds an active OS descriptor | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c` | Reading/writing through a closed or unallocated file slot |
| `buf-pos-bounded` | `0 <= buf-pos <= buf-len <= 128` | `laco/lib/scheme/file.sld` (`%refill!`, `peek-u8`, `read-u8`) | Out-of-bounds read-buffer cursor |
| `output-port-no-read-buf` | `FileOpenOut` carries no EOF flag or read-buffer state | `laco/lib/scheme/file.sld` (`open-output-file`, `write-bytevector`) | Mixing input buffer state into output ports |
| `eof-clears-buffer` | `eof` implies `FileOpenIn` with `buf-len = 0` and `buf-pos = 0` | `laco/lib/scheme/file.sld` (`%refill!`) | Returning stale bytes after EOF has been latched |

### `animula-sdd.wir`

Models the Software-Defined Device (SDD) policy hot-swap, signature and
bytecode verification gate, Device Shadow sync, and rollback state machine.

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `no-unsigned-commit` | `SddActive` requires both `sig-verified` and `bytecode-verified` | `laco/lib/animula/sdd.sld` (`sdd-apply-policy!`) | Activating an unsigned or unverified remote policy |
| `idle-staging-clean` | `SddIdle` holds `staged-ver = 0` and cleared verify flags | `laco/lib/animula/sdd.sld` (`sdd-apply-policy!`, `sdd-rollback!`) | Reusing stale verification flags across policy updates |
| `shadow-matches-active` | `shadow-ver = active-ver` | `laco/lib/animula/sdd.sld` (`sdd-update-shadow!`) | Device Shadow drifting from the running policy version |
| `versions-positive` | `active-ver >= 1` and `prev-ver >= 1` | `laco/lib/animula/sdd.sld` (`sdd-make-device`, `sdd-rollback!`) | Losing a valid fallback policy version |
| `staging-requires-tls` | `SddStaging` and `SddVerifying` require `tls-active` and `staged-ver >= 1` | `vos/linux/vos_linux.c`, `vos/zephyr/vos_zephyr.c`, `laco/lib/animula/pubsub.sld` | Staging remote policies over plaintext links |
| `rollback-preserves-prev` | `SddRollback` restores `active-ver = prev-ver` and clears `staged-ver` | `laco/lib/animula/sdd.sld` (`sdd-rollback!`) | Partial rollback leaving an inconsistent policy state |
| `protected-policy-ver` | User `sdd-update-shadow!` rejects `"policy_ver"` so `shadow-ver` stays locked to `active-ver` | `laco/lib/animula/sdd.sld` (`sdd-update-shadow!`, `%set-shadow!`) | External shadow writes desyncing reported policy version |

### `animula-pubsub.wir`

Models the unified Pub/Sub bus (`'local`, `'mqtt`, `'mqtts`, `'ble`), stream-safe
MQTT `SUBSCRIBE` with in-flight `PUBLISH` dispatch and rollback, Actor mailbox
bindings, bounded RX queue and `FT_PUBSUB` (`0x20`) frame limits (with monotonic
RX drop counter), and the host `animula-cli` BLE/USB <-> MQTT 3.1.1 bridge.

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `closed-bus-clean` | `PsClosed` holds no handle, TLS flag, pending `SUBSCRIBE`, subscriptions, actor bindings, queued frames, or frame length | `laco/lib/animula/pubsub.sld` (`bus-close`) | Use-after-close on reused fd slots or leaked callback/actor lists across close |
| `local-bus-no-handle` | `PsLocal` never holds a network/link handle or TLS state | `laco/lib/animula/pubsub.sld` (`bus-open-local`) | Attempting socket or link teardown on an in-process bus |
| `network-bus-has-handle` | Non-`PsClosed` `PsMqtt`, `PsMqtts`, and `PsBle` buses always hold an underlying handle awaiting close | `laco/lib/animula/pubsub.sld` (`bus-open-mqtt`, `bus-open-mqtts`, `bus-open-ble`) | Publishing or polling on a failed or missing transport handle |
| `mqtts-requires-tls` | Non-`PsClosed` `PsMqtts` buses always keep `tls-enabled` true | `laco/lib/animula/pubsub.sld` (`bus-open-mqtts`, `bus-tls?`), `laco/lib/animula/mqtt.sld` (`mqtt-connect-tls`) | Silently downgrading an MQTTS bus to plaintext TCP or losing TLS tag |
| `subscribing-has-pid` | `PsSubscribing` occurs only on `PsMqtt`/`PsMqtts` with a live handle and non-zero `pending-sub-pid` | `laco/lib/animula/mqtt.sld` (`mqtt-subscribe-ex`, `%await-suback`), `laco/lib/animula/pubsub.sld` (`%remote-subscribe!`) | Waiting for `SUBACK` on a non-MQTT transport or missing packet ID |
| `non-subscribing-no-pending-pid` | Outside `PsSubscribing`, `pending-sub-pid` is always `0` | `laco/lib/animula/mqtt.sld` (`%await-suback`) | Stale `SUBSCRIBE` state surviving after ACK, reject, or EOF |
| `bus-pid-nonzero` | Bus MQTT Packet Identifier stays within `1..65535` (wraps `65535 -> 1`) | `laco/lib/animula/pubsub.sld` (`%bus-next-pid!`) | Emitting forbidden packet ID `0` on `SUBSCRIBE` |
| `pubsub-bounds` | `sub-count <= 16`, `actor-bind-count <= 8`, `pending-rx <= 8`, `last-frame-bytes <= 240` | `firmware/alonzo/src/ble_frame.h`, `firmware/alonzo/src/main.c`, `laco/lib/animula/pubsub.sld`, `tools/animula-cli.in` | Unbounded lists, queue overflow (counted via `rx-drops`), or oversized `FT_PUBSUB` (`0x20`) frames |
| `bridge-requires-both-links` | `PsBrRunning` requires both `dev-link-up` and `mqtt-up` | `tools/animula-cli.in` (`do-bridge!`) | Forwarding frames with a dropped BLE/USB or MQTT TCP side |
| `mqtt-pid-nonzero` | Bridge MQTT 3.1.1 Packet Identifier stays within `1..65535` (wraps `65535 -> 1`) | `tools/animula-cli.in` (`bridge-handle-dev-frames!`) | Emitting forbidden packet ID `0` on `SUBSCRIBE` after 65535 subscriptions |

Note: `bus-open-mqtts` preserves `kind = 'mqtts` (exposed via `bus-transport`
and `bus-tls?`), `pubsub.sld` enforces `16` / `8` subscription and actor caps
plus the `240`-byte BLE frame check, and `animula-cli` drops oversized
MQTT-to-device frames with a log line instead of silently truncating them.

### `animula-obg.wir`

Models the OBG-NG incremental generational tri-color garbage collector and
invocation scratch region (`core/heap_obg.c`).

| invariant | property | source files | failure mode prevented |
| --- | --- | --- | --- |
| `obg-tricolor-strong` | No `BLACK` object holds an unshaded `WHITE` child | `core/heap_obg.c` (`obg_barrier_edge`, `promote_ref`, `shade_scratch_long_refs`) | Premature reclamation of live objects during incremental `MARK` |
| `obg-gen-remembered` | Every `GEN2`/`PERM` (or ahead-of-sweep) -> `GEN1` edge is recorded in `rem_set` | `core/heap_obg.c` (`obg_barrier_edge`, `an_heap_mark_perm`, `an_heap_set_word`) | Minor GC reclaiming `GEN1` children of `PERM`/closure-static-link/`GEN2` parents |
| `obg-scratch-no-clobber` | Re-entering `an_scratch_begin` never resets live scratch allocations | `core/heap_obg.c` (`an_scratch_begin`) | Nested calls clobbering active outer scratch objects |
| `obg-idle-clean` | `ObgIdle` holds `mark-sp = 0` and cleared `mark-overflow` | `core/heap_obg.c` (`gc_mark_step`, `gc_sweep_step`) | Stale mark stack surviving across GC cycles |
| `obg-scratch-inactive-empty` | Inactive scratch region has `scratch-used = 0` | `core/heap_obg.c` (`an_scratch_end`) | Leaked scratch bump watermark |
| `obg-rem-bounded` | `rem-count <= 64` (bounded remembered-set model) | `core/heap_obg.c` (`rem_record`) | Unbounded remembered-set overflow |
| `obg-mark-stack-bounded` | `mark-sp <= 256` (bounded mark-stack model) | `core/heap_obg.c` (`shade_ref`) | Unbounded mark-stack overflow |
| `obg-major-clears-rem-overflow` | Active Major `MARK` clears `rem-overflow` | `core/heap_obg.c` (`gc_start`) | Permanent forced Major GC after a transient overflow |

## State diagrams

Generated by `writ uml --format mermaid --diagram state`. Note that `writ uml`
labels each edge with every action that writes the state field to that target
state; exact guards and transitions are enforced in the `.wir` actions.

### `alonzo-lifecycle.wir` (`AlonzoBoard.phase`)

```mermaid
stateDiagram-v2
  %% AlonzoBoard.phase
  [*] --> BootInit
  BootInit --> RomDfu : enter-rom-dfu
  RuntimeNormal --> RomDfu : enter-rom-dfu
  RuntimeUsbDisk --> RomDfu : enter-rom-dfu
  BootError --> RomDfu : enter-rom-dfu
  RomDfu --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  BootInit --> FwErasing : fw-update-start
  FwErasing --> FwWriting : fw-update-write
  FwWriting --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  FwErasing --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  FwErasing --> BootError : fw-update-fail, boot-halt-no-app
  FwWriting --> BootError : fw-update-fail, boot-halt-no-app
  BootInit --> BleSwdAttach : ble-update-start
  BleSwdAttach --> BleErasing : ble-update-erase
  BleErasing --> BleProgramming : ble-update-program
  BleProgramming --> BleVerifying : ble-update-verify-start
  BleVerifying --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  BleSwdAttach --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  BleErasing --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  BleProgramming --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  BootInit --> RuntimeNormal : boot-jump-runtime, runtime-exit-usb-disk
  BootInit --> RuntimeUsbDisk : boot-jump-usb-disk, runtime-enter-usb-disk
  BootInit --> BootError : fw-update-fail, boot-halt-no-app
  RuntimeNormal --> RuntimeUsbDisk : boot-jump-usb-disk, runtime-enter-usb-disk
  RuntimeUsbDisk --> RuntimeNormal : boot-jump-runtime, runtime-exit-usb-disk
  RuntimeNormal --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  RuntimeUsbDisk --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
  BootError --> BootInit : dfu-flash-and-leave, fw-update-finish, fw-power-loss, ble-update-finish, ble-update-fail-quarantine, ble-power-loss, runtime-soft-reset
```

### `animula-link.wir` (`XferController.status`)

```mermaid
stateDiagram-v2
  %% XferController.status
  [*] --> Idle
  Idle --> Receiving : xfer-begin-ram, xfer-begin-sd, xfer-begin-firmware
  Receiving --> Idle : xfer-begin-ram, xfer-begin-sd, xfer-begin-firmware, xfer-data, xfer-end, xfer-abort
```
