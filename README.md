# Virtual-Klipper-Printer

A Docker container that simulates a 3D printer with Klipper, Moonraker and a webcam.
Use it to develop and test Klipper frontends and tools without a real printer.

## Quick start

You need [Docker](https://docs.docker.com/get-docker/) with Docker Compose.

```bash
git clone https://github.com/mainsail-crew/virtual-klipper-printer.git
cd virtual-klipper-printer
docker compose up -d
```

| Service | URL |
|---|---|
| Moonraker | `http://localhost:7125` |
| Webcam stream | `http://localhost:8110/?action=stream` |
| Webcam snapshot | `http://localhost:8110/?action=snapshot` |

## Configuration

The first start copies the example configs to `printer_data/config`. Enable or disable
the addons in `printer.cfg`. All pins are listed in [PINS.md](./PINS.md).

## MCU type

| `MCU_TYPE` | Simulation | Config |
|---|---|---|
| `linux` (default) | Klipper Linux MCU with simulated motion, temperatures and webcam image | `mcu_linux.cfg` |
| `avr` | Klipper AVR firmware in simulavr, for special tests only | `mcu_avr.cfg` |

To switch the type:

1. Set `MCU_TYPE=avr` in an `.env` file next to `docker-compose.yml`.
2. Include the matching `mcu_<type>.cfg` in `printer.cfg`.
3. Run `docker compose up -d`.

If your config is from an older version, copy the new files from `example-configs/` first.

The AVR simulation is slow and often shuts down with "Timer too close"
([#43](https://github.com/mainsail-crew/virtual-klipper-printer/issues/43)).

## Build your own image

For example, to use a Klipper fork:

1. Copy `docker-compose.build.yml` to `docker-compose.override.yml`.
2. Set `KLIPPER_REPO=<url>` in the `.env` file.
3. Run `docker compose up -d --build`.

For Klipper versions older than v0.14.0, also set `KLIPPER_STALL_TOLERANCE=false`.
