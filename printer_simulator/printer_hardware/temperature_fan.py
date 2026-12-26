import math
import time

from .heatbed import Heatbed
from .pin_handler import PinHandler
from .thermals import calc_adc_value


class TemperatureFan(PinHandler):
    """
    Simulates a chamber that is warmed by the heatbed and cooled by a fan.

    The temperature follows Newton's law of cooling with two neighbours, the bed and the room:
        dT/dt = k_bed * (T_bed - T) - k_room * (T - T_ambient)
    A running fan increases k_room. PWM needs no special handling: every edge switches the
    fan on or off, so the average cooling follows the duty cycle.

    Without the fan, the chamber settles halfway between room and bed temperature,
    e.g. at 40 °C with a 60 °C bed.

    Sample Config:

    [adc_temperature chamber_sensor]
    temperature1: 0
    voltage1: 0
    temperature2: 500
    voltage2: 5.0

    [temperature_fan chamber]
    pin: gpiochip0/gpio6
    sensor_type: chamber_sensor
    sensor_pin: analog4
    target_temp: 35
    min_temp: 0
    max_temp: 130
    control: watermark
    """

    def __init__(
        self,
        name: str,
        fan_pin: str,
        sensor_pin: str,
        heatbed: Heatbed,
        ambient_temp: float = 20.0,
        bed_coefficient: float = 0.01,  # k_bed, higher = the bed heats the chamber faster
        room_coefficient: float = 0.01,  # k_room with the fan off
        fan_coefficient: float = 0.06,  # added to k_room while the fan is on
    ):
        self.name = name
        self.fan_pin = fan_pin
        self.sensor_pin = sensor_pin
        self.heatbed = heatbed
        self.fan_on = False
        self._ambient_temp = ambient_temp
        self._bed_coefficient = bed_coefficient
        self._room_coefficient = room_coefficient
        self._fan_coefficient = fan_coefficient
        self._temperature = ambient_temp
        self._time = time.monotonic()

    def _update_temperature(self) -> float:
        current_time = time.monotonic()
        dt = current_time - self._time
        self._time = current_time

        # Exact solution for a constant bed temperature, which barely changes between two updates
        k_bed = self._bed_coefficient
        k_room = self._room_coefficient + (self._fan_coefficient if self.fan_on else 0.0)
        k_total = k_bed + k_room
        bed_temp = self.heatbed.thermal_mass.get()
        equilibrium = (k_bed * bed_temp + k_room * self._ambient_temp) / k_total
        self._temperature = equilibrium + (self._temperature - equilibrium) * math.exp(
            -k_total * dt
        )
        return self._temperature

    def get_name(self) -> str:
        return self.name

    @property
    def read_pins(self) -> list[str]:
        return [self.sensor_pin]

    @property
    def write_pins(self) -> list[str]:
        return [self.fan_pin]

    def set(self, key: str, value: int) -> None:
        if key == self.fan_pin:
            self._update_temperature()  # the time until now still counts for the old fan state
            self.fan_on = bool(value)
        else:
            print(f"[{self.name}] unknown pin: {key}")

    def get(self, key: str) -> int:
        if key == self.sensor_pin:
            return calc_adc_value(self._update_temperature())
        print(f"[{self.name}] unknown pin: {key}")
        return 0

    def state(self) -> dict[str, float | bool | str]:
        return {
            "type": "temperature_fan",
            "fan_on": self.fan_on,
            "temperature_c": self._update_temperature(),
        }
