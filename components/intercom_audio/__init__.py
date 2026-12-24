"""Two-way door audio for Home Assistant (through go2rtc).

Audio in:  an endless 16-bit mono WAV stream at http://<device>:<port>/audio.wav, from either
           an ADC1 pin (ESP32-C3 bench board) or any ESPHome microphone (rev B board: the
           intercom_hybrid microphone on top of the ES8388).
Audio out: raw s16le mono PCM received over UDP is played on an ESPHome speaker (optional).
"""

import esphome.codegen as cg
from esphome import pins
from esphome.components import audio, microphone, sensor, speaker
from esphome.components.esp32 import include_builtin_idf_component
import esphome.config_validation as cv
from esphome.const import (
    CONF_ID,
    CONF_MICROPHONE,
    CONF_PIN,
    CONF_PORT,
    CONF_SAMPLE_RATE,
    CONF_SPEAKER,
    STATE_CLASS_MEASUREMENT,
)

CODEOWNERS = ["@jesusvallejo"]
DEPENDENCIES = ["esp32", "network"]
AUTO_LOAD = ["sensor"]

CONF_GAIN = "gain"
CONF_LEVEL = "level"
CONF_UDP_PORT = "udp_port"

# Format of the UDP audio from Home Assistant: raw s16le mono PCM at this rate
UDP_SAMPLE_RATE = 16000

intercom_audio_ns = cg.esphome_ns.namespace("intercom_audio")
IntercomAudio = intercom_audio_ns.class_("IntercomAudio", cg.PollingComponent)

# ADC1 pins usable in continuous mode (ADC2 is unusable on the C3).
ADC1_PINS = {
    "esp32c3": [0, 1, 2, 3, 4],
    "esp32": [32, 33, 34, 35, 36, 37, 38, 39],
    "esp32s3": list(range(1, 11)),
}


def validate_adc1_pin(value):
    from esphome.components.esp32 import get_esp32_variant

    variant = get_esp32_variant().lower()
    allowed = ADC1_PINS.get(variant)
    num = value["number"]
    if allowed is not None and num not in allowed:
        raise cv.Invalid(f"GPIO{num} is not an ADC1 pin on {variant}; use one of {allowed}")
    return value


def _validate_source_options(config):
    if CONF_MICROPHONE in config:
        for key in (CONF_SAMPLE_RATE, CONF_GAIN):
            if key in config:
                raise cv.Invalid(
                    f"'{key}' only applies to the ADC '{CONF_PIN}' source; "
                    f"configure the microphone instead"
                )
    if CONF_UDP_PORT in config and CONF_SPEAKER not in config:
        raise cv.Invalid(f"'{CONF_UDP_PORT}' needs a '{CONF_SPEAKER}'")
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(IntercomAudio),
            # audio in: exactly one source
            cv.Optional(CONF_PIN): cv.All(
                pins.internal_gpio_input_pin_schema, validate_adc1_pin
            ),
            cv.Optional(CONF_MICROPHONE): microphone.microphone_source_schema(
                min_bits_per_sample=16,
                max_bits_per_sample=16,
                min_channels=1,
                max_channels=1,
            ),
            cv.Optional(CONF_SAMPLE_RATE): cv.int_range(min=8000, max=48000),
            cv.Optional(CONF_GAIN): cv.float_range(min=0.1, max=256.0),
            cv.Optional(CONF_PORT, default=8080): cv.port,
            # audio out
            cv.Optional(CONF_SPEAKER): cv.use_id(speaker.Speaker),
            cv.Optional(CONF_UDP_PORT): cv.port,
            cv.Optional(CONF_LEVEL): sensor.sensor_schema(
                accuracy_decimals=1,
                state_class=STATE_CLASS_MEASUREMENT,
                icon="mdi:waveform",
            ),
        }
    ).extend(cv.polling_component_schema("1s")),
    cv.has_exactly_one_key(CONF_PIN, CONF_MICROPHONE),
    _validate_source_options,
)


def _final_validate(config):
    if CONF_MICROPHONE in config:
        microphone.final_validate_microphone_source_schema("intercom_audio")(
            config[CONF_MICROPHONE]
        )
    if CONF_SPEAKER in config:
        # What go2rtc's ffmpeg sends back (docs/home-assistant.md): s16le, mono, 16 kHz
        audio.final_validate_audio_schema(
            "intercom_audio",
            audio_device=CONF_SPEAKER,
            bits_per_sample=16,
            channels=1,
            sample_rate=UDP_SAMPLE_RATE,
            audio_device_issue=True,
        )(config)
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_port(config[CONF_PORT]))

    if CONF_PIN in config:
        # ESPHome strips unused IDF components; we need the ADC continuous driver.
        include_builtin_idf_component("esp_adc")
        cg.add_define("USE_INTERCOM_AUDIO_ADC")
        cg.add(var.set_gpio(config[CONF_PIN]["number"]))
        cg.add(var.set_sample_rate(config.get(CONF_SAMPLE_RATE, 16000)))
        cg.add(var.set_gain(config.get(CONF_GAIN, 16.0)))
    else:
        cg.add_define("USE_INTERCOM_AUDIO_MICROPHONE")
        mic_source = await microphone.microphone_source_to_code(config[CONF_MICROPHONE])
        cg.add(var.set_microphone_source(mic_source))

    if CONF_SPEAKER in config:
        cg.add_define("USE_INTERCOM_AUDIO_SPEAKER")
        spk = await cg.get_variable(config[CONF_SPEAKER])
        cg.add(var.set_speaker(spk))
        cg.add(var.set_udp_port(config.get(CONF_UDP_PORT, 8081)))
        cg.add(var.set_udp_sample_rate(UDP_SAMPLE_RATE))

    if CONF_LEVEL in config:
        sens = await sensor.new_sensor(config[CONF_LEVEL])
        cg.add(var.set_level_sensor(sens))
