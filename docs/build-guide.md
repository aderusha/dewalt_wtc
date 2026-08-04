# ESPHome WTC gateway build guide

This guide builds the tested DeWalt Wireless Tool Control (WTC) gateway from
an ESP32-C3 Super Mini and a 433 MHz CC1101 radio module. It is written for a
first-time builder. WTC is the 433 MHz dust-extractor control system; it is not
DeWalt Tool Connect or Bluetooth.

The gateway can receive WTC START, STOP, and TOGGLE frames, publish them to
Home Assistant, transmit using its saved identity, learn a physical
transmitter's identity, and optionally translate tool identities with the
Multiplexor. Start with receive-only testing. Nothing in the initial build or
bring-up procedure requires a powered vacuum or any RF transmission.

## Safety boundary

- Disconnect USB power before moving any wire.
- Power the CC1101 from the ESP board's **3.3 V** pin, never its 5 V/VBUS pin.
  The CC1101 chip's specified operating supply is 1.8-3.6 V and its absolute
  maximum supply is 3.9 V.
- Keep the `WTC Multiplexor` switch off in HA during bring-up.


## What to buy

The first two recommended products use affiliate links. Purchases made through
them may support this project at no additional cost to you.

| Qty. | Item | What to check |
|---:|---|---|
| 1 | [ESP32-C3 Super Mini development board](https://amzn.to/4xkrhQN) | The board must expose GPIO3, GPIO4, GPIO5, GPIO6, GPIO7, GPIO10, 3V3, and GND. This guide does not cover an ESP32-S3, original ESP32, or a C3 board with a different GPIO map. |
| 1 | [433 MHz CC1101 transceiver module](https://amzn.to/4hNNuCd) | Verify that the selected option is the 433 MHz version and exposes VCC, GND, SCK, MOSI/SI, MISO/SO, CSN/CS, GDO0, and GDO2. Do not substitute a 315, 868, or 915 MHz module or a simple ASK/OOK receiver. |

There are many unofficial boards called “ESP32-C3 Super Mini.” Their physical
pin order can differ even when the printed GPIO names are the same. Wire by
the **silkscreened signal name**, not by counting header positions from an
online photograph. Likewise, some CC1101 modules use `SI`/`SO` and others use
`MOSI`/`MISO`; those names describe the same SPI connections in this guide.

## Tested connections

The repository's supported configuration uses separate data pins for transmit
and receive. GDO0 is the CC1101 asynchronous transmit-data input and GDO2 is
the receive-data output. Do not join GDO0 and GDO2.

| CC1101 label | Function | ESP32-C3 Super Mini label |
|---|---|---|
| `VCC` or `3.3V` | Radio power | `3V3` |
| `GND` | Common ground | `GND` |
| `SCK` or `SCLK` | SPI clock | `GPIO4` / `4` |
| `MOSI` or `SI` | SPI controller-to-radio data | `GPIO6` / `6` |
| `MISO` or `SO` | SPI radio-to-controller data | `GPIO5` / `5` |
| `CSN`, `CS`, or `SS` | SPI chip select | `GPIO7` / `7` |
| `GDO0` | Asynchronous transmit data | `GPIO3` / `3` |
| `GDO2` | Asynchronous receive data | `GPIO10` / `10` |

This is a logical signal map, not a drawing of either board. If the seller's
pinout does not name all eight signals, stop and identify the module before
applying power. In particular, do not infer VCC and GND from the orientation
of a different seller's board.

### Assembly

1. Disconnect USB and every other power source.
2. Solder headers or short point-to-point wires. Keep the SPI and GDO wires
   short and tidy; about 10 cm is a sensible target for this small assembly.
3. Connect GND first, then the five SPI/data signals, GDO0, GDO2, and finally
   3V3. Inspect for solder bridges and loose strands.
4. With the assembly still unpowered, use continuity mode to confirm every
   connection against the table. Confirm there is no near-zero-ohm short
   between 3V3 and GND.
5. Fit the 433 MHz antenna. Keep it away from the ESP32's PCB antenna and from
   USB wiring. If the module uses an antenna connector, attach its antenna
   before any later transmit test.
6. For first power-up, leave the assembly in the open where it can be inspected.
   If anything becomes hot, smells unusual, or repeatedly disconnects from
   USB, unplug it immediately and recheck VCC/GND.

The gateway takes 5 V through the ESP32-C3 board's USB connector. Its onboard
regulator supplies 3.3 V to the ESP32-C3 and the CC1101. Do not feed 5 V into
the CC1101, and do not also connect a separate 3.3 V supply unless its design
and common-ground arrangement have been reviewed.

## Prepare the configuration

The complete configuration is
[`examples/dewalt-wtc-gateway.yaml`](../examples/dewalt-wtc-gateway.yaml). It
loads `dewalt_wtc` directly from `github://aderusha/dewalt_wtc@main`. Use a
release tag instead of `main` when you want to pin a deployment. ESPHome
2025.12.0 or newer is required; 2025.12 was the first stable release with the
base `cc1101` component on which this integration depends.

Make a private working copy of the example before editing it. At minimum:

1. Change `device_name` to a unique lowercase name containing letters,
   numbers, and hyphens, such as `shop-wtc-gateway`.
2. Change `device_comment` to the friendly name you want in ESPHome and Home
   Assistant.
3. Keep `variant: esp32c3`, `flash_size: 4MB`, `framework: type: esp-idf`, the
   SPI/GDO pin assignments, `rmt_symbols: 48`, and the two
   `allow_other_uses: true` settings unchanged for this build.
4. Keep **both** `frequency` entries (under `cc1101:` and `dewalt_wtc:`) at
   `433.927MHz` for a new, uncalibrated CC1101. Apply a correction only after
   measuring the particular module in use.
5. Keep `device_id: auto`. A fresh node generates one nonzero six-hex-digit ID
   and persists it; an existing saved or learned value takes precedence.
6. Keep the tested `rssi_threshold: -94.5` for initial bring-up. It is a
   site-specific sensitivity setting and may need tuning after observing idle
   noise and real WTC bursts.

Create `secrets.yaml` in the same directory as the working YAML. Do not commit
this file or share it in screenshots:

```yaml
wifi_ssid: "YOUR_WIFI_NAME"
wifi_password: "YOUR_WIFI_PASSWORD"
ota_password: "CHOOSE_A_LONG_UNIQUE_PASSWORD"
```

The included `.gitignore` excludes `secrets.yaml`. Confirm it remains ignored
before entering real credentials or sharing the project directory.

## Install and flash

Use [ESPhome Device Builder](https://esphome.io/install/getting-started/#the-device-builder-interface) to compile and flash to your device.
After a successful USB installation and Wi-Fi connection, later uploads can
normally use the device hostname or ESPHome's discovered network device. Keep
physical USB access until receive-only bring-up is complete.

### Home Assistant ESPHome Device Builder alternative

If you build inside Home Assistant, copy the entire
`components/dewalt_wtc/` directory into the ESPHome configuration directory.
Copy the example YAML to your project folder and name appropriately.
Use the ESPHome editor's validation command before Install. For the first
install, select the directly connected serial device or download the firmware
and use ESPHome Web from a USB-connected computer.

## Receive-only bring-up

Keep every WTC receiver/vacuum physically unpowered for this entire section.

1. Watch the serial or network logs in Device Builder
2. Confirm the node boots without reboot loops, RMT allocation errors, or an
   ESPHome CC1101 communication error. The component's configuration output
   should include `DeWalt Wireless Tool Control`, a six-digit Device ID, the
   configured RF frequency and RSSI gate, and GDO2 function `0x0D`.
3. With the vacuum still unpowered, press a physical WTC keyfob once. The log
   should report a line like `RX TOGGLE ID=...... payload=........ family=fixed`.
   A WTC-equipped tool can also produce START/STOP frames for testing.
4. Press the same remote again after more than 350 ms. Both logical presses
   should appear in the log even if the `WTC Last Frame` text does not visibly
   change. Home Assistant can coalesce identical text states; automations
   should consume the `esphome.dewalt_wtc` event from `on_frame` instead.
5. In Home Assistant, verify that the node is online and that its Device ID,
   Last Frame, buttons, and Multiplexor entities exist. Leave Multiplexor off.
6. Unplug USB, gently move each wire, inspect again, and repeat the receive
   test before putting the assembly in an enclosure.

Passing this section proves the ESP, SPI link, GDO2 path, decoder, Wi-Fi/API,
and antenna are working without transmitting from the gateway or energizing a
vacuum.

## Troubleshooting

### No COM port or flashing fails

- Try a known USB data cable and another USB port.
- Check Windows Device Manager before and after plugging in the board.
- Enter download mode with BOOT and RESET as described above.
- Disconnect the CC1101 temporarily only after removing USB power. If the ESP
  then enumerates, recheck radio VCC/GND and solder bridges.
- Do not use GPIO18 or GPIO19 for the radio; they carry native USB on ESP32-C3.

### ESPHome cannot communicate with the CC1101

- Remove power and verify VCC is on 3V3, grounds are common, and SCK/MOSI/MISO/
  CS follow the table.
- Check the module's own pin labels. `MOSI` connects to `SI`; `MISO` connects
  to `SO`. Do not swap them based on physical position.
- Confirm the two CS declarations still use GPIO7 with
  `allow_other_uses: true` in both places.
- Shorten loose breadboard jumpers and inspect cold solder joints.
- A persistent ESPHome `FF0F was found`-style error indicates the expected
  CC1101 version register was not read; focus on SPI wiring and module power.

### The radio boots but receives nothing

- Verify that the module and antenna are explicitly for 433 MHz.
- Confirm GDO2, not GDO0, is connected to GPIO10 and `rx_pin` is still GPIO10.
- Keep `gdo0_pin` absent from the base `cc1101:` block. The WTC component uses
  separate asynchronous RMT pins; configuring base CC1101 GDO0 direction can
  disconnect the RMT transmitter path.
- Test a known physical WTC remote close to the gateway while the vacuum is
  unpowered. A generic 433 MHz weather remote is not a WTC test source.
- Watch logs at INFO. Valid frames appear as `RX ...`; ordinary idle RMT
  rollover messages are intentionally hidden at this level.
- If real bursts remain below the RSSI gate, lower `rssi_threshold` in small
  steps. If noise causes warnings or false activity, raise it. Never use RSSI
  adjustment to hide a wiring fault.
- Crystal error varies by CC1101 module. Change both frequency entries by the
  same amount only after measuring a known WTC signal and the module response
  with suitable RF test equipment. The example's calibration is not generic.

### Receive works but transmit is not attempted or does not work

Receive-only success is the required first milestone. Before any transmit
test, reread the safety boundary, attach the proper antenna, identify the
receiver's present state, arrange independent off-state telemetry, and have an
immediate STOP path. GDO0 must connect to GPIO3, `remote_transmitter` must keep
`eot_level: true`, `rmt_symbols: 48`, and `non_blocking: true`, and both
frequency entries must match. Pairing and live-vacuum validation require an
immediate STOP path and independent final-off telemetry; do not improvise a
toggle test when receiver state is uncertain.

## Known limits and assumptions

- The recommended board/module combination is an ESP32-C3 Super Mini with an
  eight-signal 433 MHz CC1101 module. Marketplace listings and board revisions
  can change, so verify the received parts against the wiring table.
- The logical wiring and firmware settings are proven, but clone board header
  order, regulator quality, RF crystal error, and antenna connector vary by
  seller. Inspect and measure the parts in hand.
- `433.927MHz` is the component default/reference setting. Individual modules
  may require measured calibration.
- This build intentionally dedicates the CC1101 to WTC. Sharing it with an
  unrelated radio protocol requires profile arbitration outside this guide.
- WTC transmit legality and permitted duty cycle depend on location and use.
  The builder is responsible for applicable radio regulations. Receive-only
  verification avoids intentional transmission from the gateway.

## Sources

Project sources:

- [`components/dewalt_wtc/README.md`](../components/dewalt_wtc/README.md) —
  supported hardware, protocol surface, calibration note, and validation.
- [`examples/dewalt-wtc-gateway.yaml`](../examples/dewalt-wtc-gateway.yaml) —
  public ESPHome, SPI, CC1101, RMT, and GPIO configuration.

Public primary/official sources:

- Texas Instruments, [CC1101 datasheet](https://www.ti.com/lit/ds/symlink/cc1101.pdf)
  — operating voltage, frequency bands, modulation, and electrical limits.
- Espressif, [ESP32-C3 series datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-c3_datasheet_en.pdf)
  — ESP32-C3 peripherals, GPIO restrictions, RMT, and USB Serial/JTAG.
- Espressif, [ESP32-C3 serial connection guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c3/get-started/establish-serial-connection.html)
  — native USB pins, COM-port connection, and manual download-mode sequence.
- ESPHome, [CC1101 component documentation](https://esphome.io/components/cc1101/)
  — SPI/CC1101 integration and troubleshooting.
- ESPHome, [installation documentation](https://esphome.io/install/) and
  [command-line getting started guide](https://esphome.io/guides/getting_started_command_line/)
  — current Windows installation, validation, flashing, and log workflow.
