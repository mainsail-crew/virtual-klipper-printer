from abc import ABC, abstractmethod
from typing import Any


class PinHandler(ABC):
    @abstractmethod
    def get_name(self) -> str:
        raise NotImplementedError

    @property
    @abstractmethod
    def read_pins(self) -> list[str]:
        raise NotImplementedError

    @property
    @abstractmethod
    def write_pins(self) -> list[str]:
        raise NotImplementedError

    @abstractmethod
    def set(self, key: str, value: int) -> None:
        raise NotImplementedError

    @abstractmethod
    def get(self, key: str) -> int:
        raise NotImplementedError

    def mcu_disconnected(self) -> None:  # noqa: B027 (optional, most components have no heater)
        """Called when the MCU is gone. Components with a heater have to turn it off."""

    @abstractmethod
    def state(self) -> dict[str, Any]:
        raise NotImplementedError
