# Alonzo FR8016HA BLE GATT Bridge Firmware

Bridges the Alonzo board's onboard `FR8016HA` Bluetooth LE co-processor to the
`STM32F411CEU6` over `UART1` (`PC6/PC7` <-> STM32 `PA2/PA3` `USART2` @ 115200).

## Boot Safety
On cold reset, `PC6/PC7` stay in SWD mode for **400 ms** before remuxing to
`UART1`. The Maker Bootloader power-cycles the FR8016HA via `PB2` before
attaching SWD, so BLE firmware updates cannot brick the module.

## GATT Service (`Animula Link`)
Advertises as `Alonzo-XXXX` with primary 128-bit service UUID:
`a1000001-414e-494d-554c-410000000001`

| Characteristic | UUID | Properties |
| --- | --- | --- |
| Console TX | `a1000002-414e-494d-554c-410000000001` | Notify |
| Console RX | `a1000003-414e-494d-554c-410000000001` | Write, Write No Resp |
| Transfer | `a1000004-414e-494d-554c-410000000001` | Write, Write No Resp, Notify |
| Device Info | `a1000005-414e-494d-554c-410000000001` | Read (cached STM32 `(info)` with 96-bit UID) |

## Build
`FR801xH-SDK` (`https://github.com/qdfreqchip/FR801xH-SDK`) is tracked as a git
submodule at `firmware/fr8016/FR801xH-SDK`:

```sh
git submodule update --init firmware/fr8016/FR801xH-SDK
make alonzo-ble
```

Output: `build/alonzo/ble/ble.bin`.

## Stage & Flash via Maker Bootloader (over USB)
```sh
make animula-cli
sudo ./build/animula-cli stage build/alonzo/ble/FR8010H.FLM
sudo ./build/animula-cli stage build/alonzo/ble/ble.bin
sudo ./build/animula-cli cmd '(reset)'
```
On reboot, the Maker Bootloader programs `ble.bin` onto the FR8016HA over SWD
and deletes both staged files from `/SD:`.

## Wireless BLE Debug & Air-Flashing (Rootless BlueZ via Guile FFI)
Discovery matches strictly on the open `ANIMULA` 128-bit Service UUID
(`a1000001-414e-494d-554c-410000000001`). On connect and disconnect, the
FR8016HA sends an `ALONZO_FT_LINK_STATE` (`0x03`) frame to the STM32 so the
status LED switches between blue breathing (connected) and green breathing
(advertising). Advertising restarts automatically after disconnect or
`GAP_EVT_ADV_END`.

```sh
./build/animula-cli scan                     # discover Animula Link devices
./build/animula-cli connect                  # auto-connect only if 1 device is visible
./build/animula-cli connect C0:4E:9C:0C:99:91 # explicit connect when 2+ devices are visible
./build/animula-cli --ble eval '(+ 20 22)'   # live Scheme eval over BLE
./build/animula-cli --ble upload app.lef     # persist .lef to /SD: over BLE
```

See [`doc/alonzo.md`](../../doc/alonzo.md) for the full LED state table and
wire protocol specification.
