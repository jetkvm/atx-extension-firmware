# ATX MQTT Bridge

USB-CDC to MQTT for the existing RP2040 ATX firmware. A Home Assistant MQTT switch uses the power LED for state and the power button for control. HDD and reset are ignored.

## Raspberry Pi OS

Install Docker Engine and the Compose plugin, and enable the MQTT integration in Home Assistant against the same broker. Connect the Pico in normal firmware mode. Identify its device path with:

```sh
ls -l /dev/serial/by-id/
getent group dialout
```

In this directory copy `.env.example` to `.env` and edit the broker credentials and `ATX_SERIAL_DEVICE`. Prefer the full /dev/serial/by-id/... path. Set `DIALOUT_GID` to the numeric group ID on the Pi. Keep .env private. The device must be present when the container starts.

```sh
cp .env.example .env
docker compose up -d --build
docker compose logs -f
```

The switch appears under the MQTT integration as device **ATX Power**. The bridge publishes discovery and availability as retained messages. Commands are never retained by Home Assistant. Use broker authentication and restricted ACLs. Set `MQTT_TLS=true` and the broker TLS port (usually 8883) for certificate-verified TLS. The broker certificate must be trusted by the container's system CA store.

Connect the power LED signal to GPIO 21 through a suitable 3.3 V-compatible interface. Set `POWER_LED_ACTIVE_LOW=true` when LOW means the LED is on, or `false` when HIGH means on. Verify the signal polarity and voltage before connecting. An unconnected input cannot provide a reliable PC power state.

## Timing and behavior

`DEBOUNCE_SECONDS` defaults to 5. After an accepted command the entity becomes unavailable until the cooldown has elapsed and serial status is fresh. Further commands during cooldown are rejected. `PULSE_SECONDS` defaults to 0.3 and must not exceed the cooldown. If the requested state differs from the LED state, the bridge sends BTN_PWR_ON followed by BTN_PWR_OFF. A short power-button press depends on the PC's OS power settings. The bridge releases power on serial reconnect and attempts release on shutdown.

The existing firmware latches the power output until OFF. A cable or host failure during a pulse can leave it asserted until reconnection or reset. For a hardware-enforced maximum pulse, add a timeout in the firmware before unattended deployment. The bridge cannot verify the PC's actual power state without connected feedback.

## Discovery payload

Published to `homeassistant/switch/atx_pi/power/config` with retain enabled. The old button discovery entry is cleared on startup.

```json
{
  "name": "Power",
  "unique_id": "atx_pi_power",
  "command_topic": "atx/atx_pi/power/set",
  "state_topic": "atx/atx_pi/power/state",
  "payload_on": "ON",
  "payload_off": "OFF",
  "state_on": "ON",
  "state_off": "OFF",
  "availability_topic": "atx/atx_pi/availability",
  "device": {
    "identifiers": ["atx_pi"],
    "name": "ATX Power"
  }
}
```

Availability payloads are `online` and `offline`. Send `ON` or `OFF` to `atx/atx_pi/power/set` without retain. State is published to `atx/atx_pi/power/state`. The bridge publishes an MQTT last will of offline if its connection is lost. Change DEVICE_ID for each device.

## Stack

Python asyncio, aiomqtt, pyserial-asyncio and pyserial provide event-driven serial and MQTT I/O. No polling of USB data is needed. The availability check runs every 100 ms. The container runs as an unprivileged user with a read-only filesystem. For serial unplug/replug, Docker's device mapping may need a container restart after the device reappears.
