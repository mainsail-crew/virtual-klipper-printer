[![License](https://img.shields.io/github/license/mainsail-crew/virtual-klipper-printer.svg)](https://github.com/mainsail-crew/virtual-klipper-printer/blob/master/LICENSE 'License')

---
# Virtual-Klipper-Printer

This project provides a Docker container that simulates a Klipper 3D printer,
allowing you to test and develop Klipper Components without needing a physical
printer. It also includes Moonraker, a dummy webcam, and a pre-configured
Klipper instance.

---

## Setup Instructions
There are two ways to set up the Virtual-Klipper-Printer. You can use the
pre-built Docker image from GitHub Container Registry or build the image
yourself using the provided Dockerfile.

### Prerequisites
* Docker and Docker Compose installed on your system (see
  [Docker Installation Guide](https://docs.docker.com/get-docker/))
* A terminal or command line interface to run Docker commands

### Option 1: Using Pre-built Docker Image (Recommended)
The recommended way to set up the Virtual-Klipper-Printer is to use the
pre-built Docker image available on GitHub Container Registry. This method is
simpler and faster, as it does not require building the image yourself.

1. Clone this repository
2. Open a terminal in the cloned folder
3. Run `docker compose up -d` to build the docker image and start the container
   in detached mode

### Option 2: Building the Docker Image Yourself
This option allows you to build the Docker image from the provided Dockerfile.
This is useful if you want to customize the image or if you prefer to build it
yourself. It's possible to change the Klipper Repo URL with this method. 

1. Clone this repository
2. Copy `docker-compose.build.yml` to `docker-compose.override.yml`.
3. Edit the `docker-compose.override.yml` file to change the `KLIPPER_REPO_URL`
   variable to your desired Klipper repository URL (default is the official
   Klipper repository)
4. Open a terminal in the cloned folder
5. Run `docker compose up -d --build` to build the docker image and start the
   container in detached mode

Alternatively you can execute `docker compose -f docker-compose.build.yml -f
docker-compose.yml up -d --build`

#### Building with an older Klipper version (KLIPPER_STALL_TOLERANCE)
The build patches the Linux MCU so that it keeps running when the host delays it
for a short time (see `config/klipper-stall-tolerance.patch`). The patch needs
source code based on Klipper v0.14.0 or newer. If it does not apply to your
repository, the build stops with an error.

To build an older version, turn the patch off with the build argument
`KLIPPER_STALL_TOLERANCE`, for example in an `.env` file next to
`docker-compose.yml`:

```
KLIPPER_STALL_TOLERANCE=false
```

If you created your `docker-compose.override.yml` before this option existed, the
setting has no effect. Copy `docker-compose.build.yml` again, or add this line
under `args`:

```
KLIPPER_STALL_TOLERANCE: ${KLIPPER_STALL_TOLERANCE:-true}
```

Without the patch, the Linux MCU can shut down with "Stepper too far in past"
when the host is busy. With the patch, it recovers from these delays:

| Printer state | Longest delay |
|---|---|
| Homing | less than 100 ms |
| Other moves | about 200 ms |
| Heater on | about 300 ms |
| Idle, heaters off | almost 2 s |

Longer delays can still cause a shutdown, usually with "Timer too close".

---

## Choosing the MCU (MCU_TYPE)
The image contains two virtual MCUs. `MCU_TYPE` selects which one runs:

| MCU_TYPE | What runs | MCU config |
|---|---|---|
| `linux` (default) | Klipper Linux MCU, hardware simulated by `printer_simulator`, rendered webcam image | `mcu_linux.cfg` |
| `avr` | Klipper AVR firmware (atmega644p) in simulavr, static webcam image | `mcu_avr.cfg` |

Set it in `docker-compose.yml`, in a `docker-compose.override.yml` or in an `.env`
file next to `docker-compose.yml`:

```
MCU_TYPE=avr
```

Then recreate the container with `docker compose up -d`.

The two MCUs use different pin names and serial ports. `mcu_<type>.cfg` holds
the `[mcu]` section and pin aliases (`[board_pins]`) for that MCU, and the addons
in `addons/` only use these aliases, so they work with both MCUs (see
[PINS.md](./PINS.md)). `printer.cfg` includes one of the MCU configs:

```
[include mcu_linux.cfg]
#[include mcu_avr.cfg]
```

On first start the example configs are copied into `printer_data/config` with the
include for the selected `MCU_TYPE` active. When you switch `MCU_TYPE` later,
switch this include in `printer.cfg` as well. The container log shows a warning
if `printer.cfg` does not include the config of the selected MCU. Configs from
older versions do not have these files yet; copy them from `~/example-configs/`
inside the container.

The AVR simulation is slow and tends to shut down with "Timer too close" during
longer moves on common CPUs (see #43); it is meant for special tests.

---

## Configure a Dummy-Webcam
To configure a dummy-webcam, use the following URLs:
   * Stream: `http://localhost:8110/?action=stream`
   * Snapshot: `http://localhost:8110/?action=snapshot`

---

## Common Docker commands
* Get all container IDs and status: `docker ps -a`
* Get only the ID of running containers: `docker ps`
* Access a containers shell: `docker exec -it printer bash`
* Start/Restart/Stop a container: `docker container start/restart/stop printer`
* Remove a container: `docker container rm printer`

## Using supervisorctl

1. Access the containers shell: `docker exec -it printer bash`
2. Use `supervisorctl status` to inspect service status
3. Start/restart/stop all services `supervisorctl start/restart/stop all`
4. Start/restart/stop a specific service `supervisorctl start/restart/stop <service_name>`

## Architecture

Inside the Docker container multiple services are started and controlled via supervisor.

- `klipper_klippy`: This is the main Klipper service that runs the Klipper firmware and handles communication with the printer.
- `klipper_mcu`: This service simulates the microcontroller unit (MCU).
- `printer_simulator`: This service simulates the printer hardware, providing fake responses to Klipper's commands.
- `moonraker`: This is the Moonraker service that provides a web API for Klipper and handles communication with the frontend.
- `webcamd`: This service simulates a webcam stream for Klipper.

The klipper_mcu is supposed to be running on a dedicated Microcontroller or SoC. The Klipper MCU code is compiled with Build-Target "Linux".  
Reading Sensor Outputs and controlling GPIO Pins etc. is done via Syscalls to specific paths/devices in the linux file tree.
For emulation of a working printer those Syscalls are intercepted (see `printer_simulator/hardware_bridge_hook.c`) and redirected to a Python-Service.  
The  Python-Service simulates a 3D Printer Hardware including thermals and the movement system.  
From the current system state an Image Stream is derived

```mermaid
graph TD 
  MAINSAIL[mainsail]
  MOONRAKER[moonraker]
  KLIPPY[klipper_klippy]
  MCU[klipper_mcu]
  SIM[printer_simulator]
  STATE[(printer_state.json)]
  RENDER[printer_renderer]
  IMG[(image0.jpg)]
  CAM[webcamd]
  MAINSAIL --http://localhost:7125--> MOONRAKER 
  MAINSAIL --http://localhost:8110--> CAM
  MOONRAKER --unix://~/printer_data/comms/klippy.sock--> KLIPPY
  KLIPPY --unix:///tmp/klipper_host_mcu--> MCU
  MCU --via hardware_bridge_hook.so unix:///tmp/printer_hook.sock--> SIM
  SIM --file write--> STATE
  STATE --file read--> RENDER
  RENDER --render image--> IMG
  CAM --read image--> IMG

```

## Performance considerations

It is expected that the klipper_mcu service is running on dedicated hardware to ensure realtime accuracy of the printer hardware.
Communication between klipper_mcu and the printer_simulator leads to latency which can trip timing safeguards in klipper.
The printer_simulator needs to execute as fast as possible to avoid this.

## Code Quality (printer_simulator)

The `printer_simulator` subproject includes:

- `ruff` for linting and formatting
- `mypy` for static type checks
- `pre-commit` for local git hooks

### Setup

```bash
cd printer_simulator
python3 -m venv .venv
source .venv/bin/activate
python -m pip install --upgrade pip
pip install -r requirements-dev.txt
cd ..
pre-commit install
```

### Manual checks

```bash
cd printer_simulator
source .venv/bin/activate
make lint
make format
make typecheck
```
