# DeWalt Wireless Tool Control for ESPHome

An external ESPHome component for receiving and transmitting DeWalt Wireless
Tool Control (WTC) frames with an ESP32-C3 and a 433 MHz CC1101 radio.

WTC is DeWalt's 433 MHz dust-extractor control system. This is separate from
DeWalt Tool Connect, the Bluetooth inventory and site-management platform.

## Use Cases

### Tool ID cloning

A DeWalt WTC dust collector can only be paired to a single tool at a time.
If you switch tools, you need to re-pair each time you reach for the next tool.
With this project you can enable "multiplex" mode, learn the ID of the paired
tool, and then send that ID whenever another tool stops or starts. Now all
of your tools can control the dust system at the same time with no re-pairing
required.

### WTC-enable dumb shop vacs

This is a Home Assistant component which allows you to control other HA-
attached devices. Plug a shop vac into a listed smart plug rated for the
vacuum's motor and inrush current, then configure Home Assistant automation to
turn the vacuum on and off when your DeWalt tools start and stop.

## Features

- Receive WTC START, STOP, and TOGGLE frames
- Transmit using a persistent 24-bit device identity
- Learn an identity from a physical WTC transmitter
- Publish frame data to ESPHome and Home Assistant automations
- Optional identity-translating Multiplexor
- Native ESPHome buttons, text entities, diagnostic sensor, and actions

This release requires an ESP32 target using the ESP-IDF framework. It has been
validated with ESPHome 2026.7.3.

## Repository layout

```text
components/dewalt_wtc/       ESPHome external component
examples/                    Generic ESP32-C3/CC1101 configuration
docs/build-guide.md          Beginner hardware and flashing guide
tests/                       Host-side protocol checks
```

## Hardware

Recommended parts:

- [ESP32-C3 Super Mini](https://amzn.to/4xkrhQN)
- [433 MHz CC1101 transceiver](https://amzn.to/4hNNuCd)

These are affiliate links. Purchases made through them support this project
at no additional cost to you.

Wire the modules as follows:

| CC1101 | ESP32-C3 |
|---|---|
| VCC / 3.3V | 3V3 |
| GND | GND |
| SCK | GPIO4 |
| MOSI / SI | GPIO6 |
| MISO / SO | GPIO5 |
| CSN / CS | GPIO7 |
| GDO0 | GPIO3 |
| GDO2 | GPIO10 |

Power the CC1101 from **3.3 V only**. Module connector order varies, so wire by
the printed signal names rather than header position. Read the
[complete build guide](docs/build-guide.md) before assembly.

## Printed enclosure

A quick-print enclosure is included under [`enclosure/`](enclosure/). No
fasteners are needed: wire the two boards with short leads, mount the 433 MHz
antenna, slide the boards into the body, and retain them with the lid.

![Assembled WTC gateway](enclosure/assembled.jpg)

## Install from Git

```yaml
external_components:
  - source: github://aderusha/dewalt_wtc@main
    components: [dewalt_wtc]
```

For a stable deployment, use a release tag instead of `main`.

Copy [examples/dewalt-wtc-gateway.yaml](examples/dewalt-wtc-gateway.yaml) into
your ESPHome configuration. It already loads the component from this GitHub
repository. Add the keys from
[examples/secrets.yaml.example](examples/secrets.yaml.example) to your private
`secrets.yaml` file.

## Safe first start

Begin receive-only with the vacuum unplugged or its battery removed. Confirm
that the CC1101 initializes and that pressing a physical WTC remote creates an
`RX` log entry.

## Usage

The default component configuration creates:

- WTC Start, Stop, and Toggle buttons
- Learn Device ID and Generate New Device ID buttons
- Device ID text entity
- Multiplexor switch
- Last Frame diagnostic text sensor

Automations should consume the `esphome.dewalt_wtc` event emitted by
`on_frame`. Last Frame is display-only; Home Assistant may coalesce identical
consecutive text states.

See the [component reference](components/dewalt_wtc/README.md) for configuration
options, actions, identity behavior, and receiver details.

## License

[MIT](LICENSE)
