from printer_hardware.axis import Axis
from printer_hardware.heatbed import Heatbed
from printer_hardware.input_pin import InputPin
from printer_hardware.output_pin import OutputPin
from printer_hardware.pin_handler import PinHandler
from printer_hardware.server import FakeHardwareServer
from printer_hardware.single_extruder import Extruder
from printer_hardware.state_io import STATE_FILE_PATH
from printer_hardware.temperature_fan import TemperatureFan

axis = [
    Axis(
        name="axis-x",
        position=150,
        min_pos=-15,
        max_pos=300,
        step_pin="chip1_gpio0",
        dir_pin="chip1_gpio1",
        enable_pin="chip1_gpio2",
        endstop_pin="chip1_gpio3",
        endstop_pos=0,
    ),
    Axis(
        name="axis-y",
        position=150,
        min_pos=-15,
        max_pos=300,
        step_pin="chip2_gpio0",
        dir_pin="chip2_gpio1",
        enable_pin="chip2_gpio2",
        endstop_pin="chip2_gpio3",
        endstop_pos=0,
    ),
    Axis(
        name="axis-z",
        position=30,
        min_pos=-2,
        max_pos=250,
        step_pin="chip3_gpio0",
        dir_pin="chip3_gpio1",
        enable_pin="chip3_gpio2",
        endstop_pin="chip3_gpio3",
        endstop_pos=0,
    ),
]
heatbed = Heatbed(name="heatbed", heater_pin="chip0_gpio0", sensor_pin="analog0")
chamber = TemperatureFan(
    name="chamber", fan_pin="chip0_gpio6", sensor_pin="analog4", heatbed=heatbed
)
extruder = Extruder(
    name="extruder",
    step_pin="chip4_gpio0",
    dir_pin="chip4_gpio1",
    enable_pin="chip4_gpio2",
    heater_pin="chip4_gpio3",
    sensor_pin="analog1",
)
extruder1 = Extruder(
    name="extruder1",
    step_pin="chip5_gpio0",
    dir_pin="chip5_gpio1",
    enable_pin="chip5_gpio2",
    heater_pin="chip5_gpio3",
    sensor_pin="analog2",
)
io_pins: list[PinHandler] = [
    InputPin(name="filament_sensor", pin="chip6_gpio3", initial_value=1),
    OutputPin(name="fan", pin="chip6_gpio0"),
    OutputPin(name="heater_fan", pin="chip6_gpio1"),
    OutputPin(name="controller_fan", pin="chip6_gpio2"),
    OutputPin(name="output_pin", pin="chip6_gpio4"),
    # "Generic 3950" thermistor (100k) with Klipper's default 4.7k pullup at 25 °C:
    # 4095 * 100 / (100 + 4.7)
    InputPin(name="temp_sensor", pin="analog3", initial_value=3911),
]

if __name__ == "__main__":
    fake_server = FakeHardwareServer(
        hardware_components=axis + [heatbed, chamber, extruder, extruder1] + io_pins,
        state_file_path=STATE_FILE_PATH,
    )
    fake_server.run()
