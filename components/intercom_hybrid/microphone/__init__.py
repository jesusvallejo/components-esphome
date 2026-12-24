"""Hybrid (echo removal) for the Golmar UNO audio line, as a microphone platform.

The codec samples line A on its LEFT input and a copy of our own TX on its RIGHT input
(hardware/gen/design.py, rev B). This microphone outputs LEFT - k * RIGHT as mono audio: the
door panel's audio without our own voice, which the line also carries while we talk.
"""

import esphome.codegen as cg
from esphome.components import audio, microphone
import esphome.config_validation as cv
from esphome.const import (
    CONF_BITS_PER_SAMPLE,
    CONF_CHANNELS,
    CONF_ID,
    CONF_MICROPHONE,
    PLATFORM_ESP32,
)
from esphome.types import ConfigType

from .. import intercom_hybrid_ns

AUTO_LOAD = ["audio"]
DEPENDENCIES = ["microphone"]

CONF_ECHO_RATIO = "echo_ratio"
CONF_OUTPUT_GAIN = "output_gain"
CONF_VOICE_FILTER = "voice_filter"

IntercomHybridMicrophone = intercom_hybrid_ns.class_(
    "IntercomHybridMicrophone", cg.Component, microphone.Microphone
)


def _set_stream_limits(config: ConfigType) -> ConfigType:
    # Two source channels in, one out; the sample rate is the source microphone's
    audio.set_stream_limits(
        min_bits_per_sample=16,
        max_bits_per_sample=16,
        min_channels=1,
        max_channels=1,
    )(config)
    return config


CONFIG_SCHEMA = cv.All(
    microphone.MICROPHONE_SCHEMA.extend(
        {
            cv.GenerateID(): cv.declare_id(IntercomHybridMicrophone),
            # channels: [line, reference]; with the ES8388 that is [0, 1] (LIN1, RIN1)
            cv.Required(CONF_MICROPHONE): microphone.microphone_source_schema(
                min_bits_per_sample=16,
                max_bits_per_sample=16,
                min_channels=2,
                max_channels=2,
            ),
            # k = Z_line / (Z_line + 1 kOhm); 0.5 for the 1 kOhm line the handset is balanced for
            cv.Optional(CONF_ECHO_RATIO, default=0.5): cv.float_range(min=0.0, max=2.0),
            # Mains hum removal, 250-3800 Hz band, treble lift and limiter
            cv.Optional(CONF_VOICE_FILTER, default=False): cv.boolean,
            cv.Optional(CONF_OUTPUT_GAIN, default=1.0): cv.float_range(min=0.1, max=50.0),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on([PLATFORM_ESP32]),
    _set_stream_limits,
)


FINAL_VALIDATE_SCHEMA = cv.Schema(
    {
        cv.Required(
            CONF_MICROPHONE
        ): microphone.final_validate_microphone_source_schema("intercom_hybrid"),
    },
    extra=cv.ALLOW_EXTRA,
)


async def to_code(config: ConfigType) -> None:
    mic_source = await microphone.microphone_source_to_code(config[CONF_MICROPHONE])
    var = cg.new_Pvariable(config[CONF_ID], mic_source)
    await cg.register_component(var, config)
    await microphone.register_microphone(var, config)

    cg.add(var.set_echo_ratio(config[CONF_ECHO_RATIO]))
    cg.add(var.set_voice_filter(config[CONF_VOICE_FILTER]))
    cg.add(var.set_output_gain(config[CONF_OUTPUT_GAIN]))
