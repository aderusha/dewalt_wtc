from esphome import automation, pins
from esphome.automation import maybe_simple_id
import esphome.codegen as cg
from esphome.components import (
    button,
    cc1101,
    remote_transmitter,
    spi,
    switch,
    text,
    text_sensor,
)
import esphome.config_validation as cv
from esphome.const import (
    CONF_COMMAND,
    CONF_FREQUENCY,
    CONF_ID,
    CONF_NAME,
    ENTITY_CATEGORY_CONFIG,
    ENTITY_CATEGORY_DIAGNOSTIC,
)
from esphome.helpers import fnv1_hash

CODEOWNERS = []
DEPENDENCIES = ["cc1101", "remote_transmitter", "spi"]
AUTO_LOAD = ["button", "switch", "text", "text_sensor"]
MULTI_CONF = True

CONF_CC1101_ID = "cc1101_id"
CONF_TRANSMITTER_ID = "transmitter_id"
CONF_RX_PIN = "rx_pin"
CONF_RSSI_THRESHOLD = "rssi_threshold"
CONF_DEVICE_ID = "device_id"
CONF_TOGGLE_ID = "toggle_id"
CONF_START_BUTTON = "start_button"
CONF_STOP_BUTTON = "stop_button"
CONF_TOGGLE_BUTTON = "toggle_button"
CONF_LEARN_ID_BUTTON = "learn_id_button"
CONF_GENERATE_ID_BUTTON = "generate_id_button"
CONF_MULTIPLEXOR_SWITCH = "multiplexor_switch"
CONF_DEVICE_ID_TEXT = "device_id_text"
CONF_LAST_FRAME = "last_frame"
CONF_ON_FRAME = "on_frame"

dewalt_wtc_ns = cg.esphome_ns.namespace("dewalt_wtc")
DewaltWtcComponent = dewalt_wtc_ns.class_(
    "DewaltWtcComponent", cg.Component, spi.SPIDevice
)
WtcButton = dewalt_wtc_ns.class_("WtcButton", button.Button)
WtcMultiplexorSwitch = dewalt_wtc_ns.class_("WtcMultiplexorSwitch", switch.Switch)
WtcDeviceIdText = dewalt_wtc_ns.class_("WtcDeviceIdText", text.Text)
WtcCommand = dewalt_wtc_ns.enum("WtcCommand", True)
WtcButtonType = dewalt_wtc_ns.enum("WtcButtonType", True)

CurrentCommandAction = dewalt_wtc_ns.class_("CurrentCommandAction", automation.Action)
SendAction = dewalt_wtc_ns.class_("SendAction", automation.Action)
SetDeviceIdAction = dewalt_wtc_ns.class_("SetDeviceIdAction", automation.Action)
GenerateDeviceIdAction = dewalt_wtc_ns.class_("GenerateDeviceIdAction", automation.Action)


def _hex_id(value, digits):
    value = cv.string_strict(value).strip()
    cleaned = value[2:] if value.lower().startswith("0x") else value
    if len(cleaned) != digits or any(character not in "0123456789abcdefABCDEF" for character in cleaned):
        raise cv.Invalid(f"ID must contain exactly {digits} hexadecimal digits")
    return int(cleaned, 16)


def _tool_id(value):
    if isinstance(value, str) and value.strip().lower() == "auto":
        return None
    parsed = _hex_id(value, 6)
    if parsed == 0:
        raise cv.Invalid("device ID 000000 is reserved")
    return parsed


def _toggle_id(value):
    return _hex_id(value, 8)


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(DewaltWtcComponent),
            cv.Required(CONF_CC1101_ID): cv.use_id(cc1101.CC1101Component),
            cv.Required(CONF_TRANSMITTER_ID): cv.use_id(
                remote_transmitter.RemoteTransmitterComponent
            ),
            cv.Required(CONF_RX_PIN): pins.internal_gpio_input_pin_schema,
            cv.Optional(CONF_RSSI_THRESHOLD, default=-90.0): cv.float_range(
                min=-120.0, max=-20.0
            ),
            cv.Optional(CONF_DEVICE_ID, default="auto"): _tool_id,
            cv.Optional(CONF_FREQUENCY, default="433.927MHz"): cv.frequency,
            cv.Optional(CONF_TOGGLE_ID): _toggle_id,
            cv.Optional(
                CONF_START_BUTTON,
                default={CONF_NAME: "WTC Start"},
            ): button.button_schema(WtcButton),
            cv.Optional(
                CONF_STOP_BUTTON,
                default={CONF_NAME: "WTC Stop"},
            ): button.button_schema(WtcButton),
            cv.Optional(
                CONF_TOGGLE_BUTTON,
                default={CONF_NAME: "WTC Toggle"},
            ): button.button_schema(WtcButton),
            cv.Optional(
                CONF_LEARN_ID_BUTTON,
                default={CONF_NAME: "WTC Learn Device ID"},
            ): button.button_schema(
                WtcButton,
                entity_category=ENTITY_CATEGORY_CONFIG,
                icon="mdi:radio-tower",
            ),
            cv.Optional(
                CONF_GENERATE_ID_BUTTON,
                default={CONF_NAME: "WTC Generate New Device ID"},
            ): button.button_schema(
                WtcButton,
                entity_category=ENTITY_CATEGORY_CONFIG,
                icon="mdi:dice-multiple",
            ),
            cv.Optional(
                CONF_MULTIPLEXOR_SWITCH,
                default={CONF_NAME: "WTC Multiplexor"},
            ): switch.switch_schema(
                WtcMultiplexorSwitch,
                icon="mdi:call-merge",
            ),
            cv.Optional(
                CONF_DEVICE_ID_TEXT,
                default={CONF_NAME: "WTC Device ID"},
            ): text.text_schema(
                WtcDeviceIdText,
                entity_category=ENTITY_CATEGORY_CONFIG,
                icon="mdi:identifier",
                mode="TEXT",
            ),
            cv.Optional(
                CONF_LAST_FRAME,
                default={CONF_NAME: "WTC Last Frame"},
            ): text_sensor.text_sensor_schema(
                entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
                icon="mdi:radio-tower",
            ),
            cv.Optional(CONF_ON_FRAME): automation.validate_automation(single=True),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(spi.spi_device_schema(cs_pin_required=True)),
    cv.only_on_esp32,
    cv.only_with_framework("esp-idf"),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await spi.register_spi_device(var, config)

    radio = await cg.get_variable(config[CONF_CC1101_ID])
    transmitter = await cg.get_variable(config[CONF_TRANSMITTER_ID])
    cg.add(var.set_radio(radio))
    cg.add(var.set_transmitter(transmitter))
    rx_pin = await cg.gpio_pin_expression(config[CONF_RX_PIN])
    cg.add(var.set_rx_pin(rx_pin))
    cg.add(var.set_rssi_threshold(config[CONF_RSSI_THRESHOLD]))
    cg.add(var.set_preference_key(fnv1_hash(f"dewalt_wtc:{config[CONF_ID]}")))
    cg.add(
        var.set_fixed_toggle_preference_key(
            fnv1_hash(f"dewalt_wtc_fixed_toggle:{config[CONF_ID]}")
        )
    )
    cg.add(
        var.set_multiplexor_preference_key(
            fnv1_hash(f"dewalt_wtc_multiplexor:{config[CONF_ID]}")
        )
    )
    cg.add(var.set_frequency(config[CONF_FREQUENCY]))
    if config[CONF_DEVICE_ID] is not None:
        cg.add(var.set_initial_device_id(config[CONF_DEVICE_ID]))
    if CONF_TOGGLE_ID in config:
        cg.add(var.set_toggle_id(config[CONF_TOGGLE_ID]))

    button_types = {
        CONF_START_BUTTON: WtcButtonType.START,
        CONF_STOP_BUTTON: WtcButtonType.STOP,
        CONF_TOGGLE_BUTTON: WtcButtonType.TOGGLE,
        CONF_LEARN_ID_BUTTON: WtcButtonType.LEARN_ID,
        CONF_GENERATE_ID_BUTTON: WtcButtonType.GENERATE_ID,
    }
    for key, button_type in button_types.items():
        if key not in config:
            continue
        conf = config[key]
        child = cg.new_Pvariable(conf[CONF_ID], var, button_type)
        await button.register_button(child, conf)

    multiplexor_conf = config[CONF_MULTIPLEXOR_SWITCH]
    multiplexor_switch = cg.new_Pvariable(multiplexor_conf[CONF_ID], var)
    await switch.register_switch(multiplexor_switch, multiplexor_conf)
    cg.add(var.set_multiplexor_switch(multiplexor_switch))

    device_id_conf = config[CONF_DEVICE_ID_TEXT]
    device_id_text = cg.new_Pvariable(device_id_conf[CONF_ID], var)
    await text.register_text(
        device_id_text,
        device_id_conf,
        min_length=6,
        max_length=6,
        pattern="[0-9A-Fa-f]{6}",
    )
    cg.add(var.set_device_id_text(device_id_text))

    last_frame = await text_sensor.new_text_sensor(config[CONF_LAST_FRAME])
    cg.add(var.set_last_frame_sensor(last_frame))

    if CONF_ON_FRAME in config:
        await automation.build_automation(
            var.get_frame_trigger(),
            [
                (cg.std_string, "device_id"),
                (cg.std_string, "command"),
                (cg.std_string, "family"),
                (cg.std_string, "payload"),
            ],
            config[CONF_ON_FRAME],
        )


BASE_ACTION_SCHEMA = cv.Schema(
    {cv.Required(CONF_ID): cv.use_id(DewaltWtcComponent)}
)
SIMPLE_ACTION_SCHEMA = maybe_simple_id(
    {cv.Required(CONF_ID): cv.use_id(DewaltWtcComponent)}
)


def _register_current_action(name, command):
    @automation.register_action(name, CurrentCommandAction, SIMPLE_ACTION_SCHEMA, synchronous=True)
    async def current_action_to_code(config, action_id, template_arg, args):
        var = cg.new_Pvariable(action_id, template_arg)
        await cg.register_parented(var, config[CONF_ID])
        cg.add(var.set_command(command))
        return var


_register_current_action("dewalt_wtc.start", WtcCommand.START)
_register_current_action("dewalt_wtc.stop", WtcCommand.STOP)
_register_current_action("dewalt_wtc.toggle", WtcCommand.TOGGLE)


@automation.register_action(
    "dewalt_wtc.send",
    SendAction,
    BASE_ACTION_SCHEMA.extend(
        {
            cv.Required(CONF_COMMAND): cv.templatable(cv.string_strict),
            cv.Required(CONF_DEVICE_ID): cv.templatable(cv.string_strict),
        }
    ),
    synchronous=True,
)
async def send_action_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    command = await cg.templatable(config[CONF_COMMAND], args, cg.std_string)
    device_id = await cg.templatable(config[CONF_DEVICE_ID], args, cg.std_string)
    cg.add(var.set_command(command))
    cg.add(var.set_device_id(device_id))
    return var


@automation.register_action(
    "dewalt_wtc.set_device_id",
    SetDeviceIdAction,
    BASE_ACTION_SCHEMA.extend(
        {cv.Required(CONF_DEVICE_ID): cv.templatable(cv.string_strict)}
    ),
    synchronous=True,
)
async def set_device_id_action_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    device_id = await cg.templatable(config[CONF_DEVICE_ID], args, cg.std_string)
    cg.add(var.set_device_id(device_id))
    return var


@automation.register_action(
    "dewalt_wtc.generate_device_id",
    GenerateDeviceIdAction,
    SIMPLE_ACTION_SCHEMA,
    synchronous=True,
)
async def generate_device_id_action_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    return var
