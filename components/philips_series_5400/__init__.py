"""ESPHome custom component for Philips Series 5400 coffee machine.

Exposes a component that acts as a MITM (Man-in-the-Middle) between the Display 
and the Mainboard via two UARTs. It allows injecting commands (power on/off, coffee recipes),
sniffing real Display recipes, and tracking the machine state.

Minimal YAML schema:
    philips_series_5400:
      id: philip
      display_uart: uart_display
      mainboard_uart: uart_mainboard
      power_button_pin:
        number: GPIO12
        mode:
          output: true
      debug: true
      state_sensor:
        name: "Machine State"
        id: stato_macchina_sens
      sens_90:
        name: "Last Recipe 90"
        id: ricetta_90
        entity_category: diagnostic
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import uart, sensor, text_sensor
from esphome.const import CONF_ID

# ─── CONFIGURATION CONSTANTS ───────────────────────────────────────────────
CONF_DISPLAY_UART = "display_uart"
CONF_MAINBOARD_UART = "mainboard_uart"
CONF_DEBUG = "debug"
CONF_POWER_BUTTON_PIN = "power_button_pin"

# Machine state sensor (numeric)
CONF_STATE_SENSOR = "state_sensor"
# Text sensor capturing the payload of the 90 RECIPE command
CONF_SENS_90 = "sens_90"

DEPENDENCIES = ["uart"]
AUTO_LOAD = ["sensor", "text_sensor"]

philips_series_5400_ns = cg.esphome_ns.namespace("philips_series_5400")
PhilipsSeries5400 = philips_series_5400_ns.class_("PhilipsSeries5400", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(PhilipsSeries5400),
        cv.Required(CONF_DISPLAY_UART): cv.use_id(uart.UARTComponent),
        cv.Required(CONF_MAINBOARD_UART): cv.use_id(uart.UARTComponent),
        cv.Optional(CONF_POWER_BUTTON_PIN): pins.gpio_output_pin_schema,
        cv.Optional(CONF_DEBUG, default=False): cv.boolean,
        cv.Optional(CONF_STATE_SENSOR): sensor.sensor_schema(),
        cv.Optional(CONF_SENS_90): text_sensor.text_sensor_schema(),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    disp = await cg.get_variable(config[CONF_DISPLAY_UART])
    cg.add(var.set_display_uart(disp))

    main = await cg.get_variable(config[CONF_MAINBOARD_UART])
    cg.add(var.set_mainboard_uart(main))

    if CONF_POWER_BUTTON_PIN in config:
        pin = await cg.gpio_pin_expression(config[CONF_POWER_BUTTON_PIN])
        cg.add(var.set_power_button_pin(pin))

    cg.add(var.set_debug(config[CONF_DEBUG]))

    if CONF_STATE_SENSOR in config:
        sens = await sensor.new_sensor(config[CONF_STATE_SENSOR])
        cg.add(var.set_work_sensor(sens))

    if CONF_SENS_90 in config:
        sens = await text_sensor.new_text_sensor(config[CONF_SENS_90])
        cg.add(var.set_sens_90(sens))