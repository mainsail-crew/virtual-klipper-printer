import os
import select
import socket
import threading

from .pin_handler import PinHandler
from .state_io import STATE_FILE_PATH, atomic_write_json, build_printer_state

# How often subscribed values are checked for changes while no pin is written (temperatures)
PUSH_INTERVAL = 0.05


class FakeHardwareServer:
    def __init__(
        self,
        hardware_components: list[PinHandler],
        socket_path: str = "/tmp/printer_hook.sock",
        state_file_path: str = STATE_FILE_PATH,
        state_write_interval: float = 0.2,
    ):
        self.hardware_components = hardware_components
        self.read_mapping: dict[str, PinHandler] = {}
        self.write_mapping: dict[str, PinHandler] = {}
        for component in hardware_components:
            for pin in component.read_pins:
                if pin in self.read_mapping:
                    raise ValueError(
                        f"Pin {pin} is already assigned to another component for reading!"
                    )
                self.read_mapping[pin] = component
            for pin in component.write_pins:
                if pin in self.write_mapping:
                    raise ValueError(
                        f"Pin {pin} is already assigned to another component for writing!"
                    )
                self.write_mapping[pin] = component
        self.socket_path = socket_path
        self.lock = threading.Lock()
        self.state_file_path = state_file_path
        self.state_write_interval = state_write_interval
        self._unknown_keys: set[str] = set()

    def _write_state(self) -> None:
        with self.lock:
            state = build_printer_state(self.hardware_components)
        # Without the lock: a slow disk must not delay pin updates
        atomic_write_json(self.state_file_path, state)

    def _report_unknown(self, key: str) -> None:
        """Log a key without a simulated component once, steps or PWM would flood the log."""
        if key not in self._unknown_keys:
            self._unknown_keys.add(key)
            print(f"[server] no simulated component for {key}: reads return 0, writes are ignored")

    def set(self, key: str, value: int) -> None:
        """Set the value of a writable hardware pin.

        Parameters:
            key: The name or identifier of the hardware pin to update.
            value: The integer value to write to the specified pin.
        """
        with self.lock:
            if key in self.write_mapping:
                self.write_mapping[key].set(key, value)
            else:
                self._report_unknown(key)

    def get(self, key: str) -> int:
        with self.lock:
            if key in self.read_mapping:
                return self.read_mapping[key].get(key)
            self._report_unknown(key)
            return 0

    def _push_changes(self, conn: socket.socket, subscribed: dict[str, int]) -> None:
        for key, last in subscribed.items():
            value = self.get(key)
            if value != last:
                subscribed[key] = value
                conn.sendall(f"VAL {key} {value}\n".encode())

    def _handle_command(
        self, conn: socket.socket, parts: list[str], subscribed: dict[str, int]
    ) -> None:
        if parts[0] == "GET" and len(parts) == 2:
            conn.sendall(f"{self.get(parts[1])}\n".encode())
        elif parts[0] == "SUB" and len(parts) == 2:
            key = parts[1]
            value = self.get(key)
            # The hook waits for an answer, but the value of an unknown key never changes
            if key in self.read_mapping:
                subscribed[key] = value
            conn.sendall(f"VAL {key} {value}\n".encode())
        elif parts[0] in ("SET", "SETQ") and len(parts) == 3:
            self.set(parts[1], int(parts[2]))
            if parts[0] == "SET":
                conn.sendall(b"OK\n")
            self._push_changes(conn, subscribed)
        else:
            conn.sendall(b"ERR malformed command\n")

    def _handle_client(self, conn: socket.socket) -> None:
        """Serve one connection; the hook keeps it open and sends one command per line.

        GET answers with the value, SET with OK, SETQ (quiet set, used for step pulses) not at all.
        SUB subscribes to a readable key: its value is sent at once as "VAL key value" and then
        again whenever it changes (after writes and by a periodic check for time-based values
        such as temperatures). The hook answers reads from these pushed values without waiting.
        """
        subscribed: dict[str, int] = {}
        pending = b""
        is_mcu = False  # only the hook sends SETQ, other clients may connect for debugging
        # Any error closes the connection, so the hook notices it and stops the MCU instead
        # of using outdated values. Everything but a lost connection is a bug and gets a traceback.
        with conn:
            try:
                while True:
                    readable, _, _ = select.select([conn], [], [], PUSH_INTERVAL)
                    if not readable:
                        self._push_changes(conn, subscribed)
                        continue
                    chunk = conn.recv(65536)
                    if not chunk:
                        return
                    *lines, pending = (pending + chunk).split(b"\n")
                    for line in lines:
                        parts = line.decode().split()
                        if parts:
                            is_mcu = is_mcu or parts[0] == "SETQ"
                            self._handle_command(conn, parts, subscribed)
            except ConnectionError as e:
                # The MCU was stopped or restarted while a value was sent
                print(f"[server] connection lost: {e}")
            finally:
                # Without the MCU nobody controls the heaters, they would heat without a limit
                if is_mcu:
                    with self.lock:
                        for component in self.hardware_components:
                            component.mcu_disconnected()

    def run(self) -> None:
        if os.path.exists(self.socket_path):
            os.remove(self.socket_path)

        self._write_state()
        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(self.socket_path)
        server.listen(5)
        print(f"[server] listening on {self.socket_path}")

        # Accept connections and write the state file in the main thread: if one of them fails,
        # the process exits with the error and supervisor restarts it.
        while True:
            readable, _, _ = select.select([server], [], [], self.state_write_interval)
            if readable:
                conn, _ = server.accept()
                threading.Thread(target=self._handle_client, args=(conn,), daemon=True).start()
            else:
                self._write_state()
