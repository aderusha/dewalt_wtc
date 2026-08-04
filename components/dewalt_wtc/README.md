# `dewalt_wtc` component reference

The `dewalt_wtc` external component provides bidirectional DeWalt Wireless
Tool Control over a CC1101 configured for asynchronous 2-FSK operation.

It requires:

- an ESP32 target;
- the ESP-IDF framework;
- ESPHome's `cc1101`, `remote_transmitter`, and `spi` components;
- separate CC1101 GDO0 transmit and GDO2 receive connections.

Unsupported platforms and Arduino-framework builds are rejected during YAML
validation.

## Required configuration

```yaml
dewalt_wtc:
  id: wtc
  cc1101_id: cc1101_radio
  transmitter_id: rf_tx
  rx_pin: GPIO10
  cs_pin:
    number: GPIO7
    allow_other_uses: true
  frequency: 433.927MHz
  rssi_threshold: -90.0
  device_id: auto
```

The component and base `cc1101` component share one physical SPI device. Use
the same chip-select GPIO in both declarations and set
`allow_other_uses: true` on both.

`frequency` must also match the value under `cc1101`. Start at `433.927MHz`.
Only apply a correction after measuring the particular module in use.

## Hardware behavior

GDO0 carries asynchronous transmit data from ESP32 RMT to the CC1101. GDO2
carries asynchronous receive data from the CC1101 to a separate ESP32 RMT
channel. Do not join GDO0 and GDO2, and do not configure the base CC1101
component's `gdo0_pin` for this arrangement.

On ESP32-C3, configure `remote_transmitter` with `rmt_symbols: 48`; the WTC
receiver uses another 48-symbol RMT block.

The component configures the radio for the WTC profile while active. Sharing
the CC1101 with another protocol requires external profile arbitration and is
not supported by the included example.

## Identities

`device_id` accepts `auto` or exactly six hexadecimal digits. `000000` is
reserved. With `auto`, the component creates and persists a random nonzero
24-bit ID on first boot.

A value learned from a physical transmitter, entered through the Device ID
text entity, set through an action, or generated later is stored in ESPHome
preferences and takes precedence over the YAML seed.

When learning a fixed/keyfob frame, the component retains its complete fixed
payload for exact TOGGLE replay while exposing a six-digit operator-facing ID.
For an entered, generated, or tool-learned ID, it derives the corresponding
fixed TOGGLE representation.

Generating or entering an ID does not pair it with a receiver. Pairing and any
transmit test can start connected equipment; keep STOP immediately available
and verify the final off state independently.

## Entities

The component creates these entities by default:

- WTC Start
- WTC Stop
- WTC Toggle
- WTC Learn Device ID
- WTC Generate New Device ID
- WTC Multiplexor
- WTC Device ID
- WTC Last Frame

Entity schemas can be overridden or disabled using the corresponding options
shown in `__init__.py`.

## Automation actions

```yaml
- dewalt_wtc.start: wtc
- dewalt_wtc.stop: wtc
- dewalt_wtc.toggle: wtc

- dewalt_wtc.send:
    id: wtc
    command: START
    device_id: "123456"

- dewalt_wtc.set_device_id:
    id: wtc
    device_id: "123456"

- dewalt_wtc.generate_device_id: wtc
```

`dewalt_wtc.send` accepts START, STOP, and TOGGLE with a six-digit device ID.
`RAW_TOGGLE` is also available for an explicitly supplied eight-digit fixed
payload.

## Receive trigger

`on_frame` supplies four strings:

- `device_id`: six hexadecimal digits;
- `command`: START, STOP, or TOGGLE;
- `family`: tool or fixed;
- `payload`: the complete eight-digit decoded payload.

```yaml
dewalt_wtc:
  # ...required configuration...
  on_frame:
    then:
      - homeassistant.event:
          event: esphome.dewalt_wtc
          data:
            device_id: !lambda return device_id;
            command: !lambda return command;
            family: !lambda return family;
            payload: !lambda return payload;
```

Every accepted logical frame invokes `on_frame`. Duplicate physical copies
inside the deduplication window are collapsed. Use the event for automations;
the Last Frame text sensor is intended only as a diagnostic display.

## Learning and Multiplexor

Learn Device ID opens a 60-second receive window. The next valid tool START or
STOP, or fixed TOGGLE, supplies the new persistent identity. Learning is
applied before Multiplexor routing.

When enabled, Multiplexor retransmits a received foreign tool START or STOP
using the gateway's saved identity. It does not forward fixed TOGGLE frames or
frames already using the saved identity. Multiplexor is off by default.

## Receiver tuning

The GDO2 RMT receiver stays pre-armed and uses a bounded rolling window. RSSI
and structural gates limit expensive decode attempts. Valid repeated copies
are deduplicated before events or forwarding.

Choose `rssi_threshold` above the installation's idle-noise peaks and below
the weakest desired WTC signal. Begin with the example's `-90.0` dBm and tune
in small steps only after the SPI and GDO2 wiring has been verified.

Normal idle capture rollover messages log at VERBOSE. Dropped batches and
receiver failures remain visible at warning or error level, and decoded frames
are visible at INFO.

## Full example

See [`../../examples/dewalt-wtc-gateway.yaml`](../../examples/dewalt-wtc-gateway.yaml).
