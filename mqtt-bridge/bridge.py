import asyncio
import json
import logging
import os
import random
import signal
import ssl
import time

import aiomqtt
import serial
import serial_asyncio

logging.basicConfig(level=os.getenv("LOG_LEVEL", "INFO"), format="%(asctime)s %(levelname)s %(message)s")
log = logging.getLogger("atx")


def seconds(name, default, minimum, maximum):
    value = float(os.getenv(name, default))
    if not minimum <= value <= maximum:
        raise ValueError(f"{name} must be between {minimum} and {maximum}")
    return value


DEVICE = os.getenv("DEVICE_ID", "atx_pi")
if not DEVICE or any(c not in "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-" for c in DEVICE):
    raise ValueError("Invalid DEVICE_ID")
BASE = f"atx/{DEVICE}"
AVAIL = f"{BASE}/availability"
COMMAND = f"{BASE}/power/set"
STATE = f"{BASE}/power/state"
DISCOVERY = f"homeassistant/switch/{DEVICE}/power/config"
OLD_DISCOVERY = f"homeassistant/button/{DEVICE}/power/config"
POWER_LED_ACTIVE_LOW = os.getenv("POWER_LED_ACTIVE_LOW", "true").lower() == "true"
COOLDOWN = seconds("DEBOUNCE_SECONDS", "5", 0.5, 3600)
PULSE = seconds("PULSE_SECONDS", "0.3", 0.05, 2)
STALE = seconds("STATUS_TIMEOUT_SECONDS", "4", 2, 60)
CONFIG = {
    "name": "Power",
    "unique_id": f"{DEVICE}_power",
    "command_topic": COMMAND,
    "state_topic": STATE,
    "payload_on": "ON",
    "payload_off": "OFF",
    "state_on": "ON",
    "state_off": "OFF",
    "availability_topic": AVAIL,
    "device": {"identifiers": [DEVICE], "name": os.getenv("DEVICE_NAME", "ATX Power")},
}


def power_from_status(line):
    """Decode only the second bit of the firmware's HDD, PWR, RST, BTN frame."""
    if len(line) != 4 or any(c not in b"01" for c in line):
        return None
    high = line[1] == ord("1")
    return not high if POWER_LED_ACTIVE_LOW else high


class Bridge:
    def __init__(self):
        self.writer = None
        self.last_status = 0.0
        self.power_state = None
        self.locked_until = 0.0
        self.pulsing = False

    def ready(self):
        return (self.writer is not None and self.power_state is not None and not self.writer.is_closing()
                and time.monotonic() - self.last_status < STALE
                and time.monotonic() >= self.locked_until and not self.pulsing)

    async def serial_loop(self):
        delay = 1
        while True:
            writer = None
            try:
                reader, writer = await serial_asyncio.open_serial_connection(
                    url=os.getenv("SERIAL_PORT", "/dev/atx"), baudrate=115200, limit=256)
                # Release any output left active by a previous connection.
                writer.write(b"BTN_PWR_OFF\n")
                await writer.drain()
                self.writer = writer
                log.info("Serial connected")
                while True:
                    line = await asyncio.wait_for(reader.readline(), timeout=STALE)
                    if not line:
                        raise OSError("Serial disconnected")
                    line = line.strip()
                    state = power_from_status(line)
                    if state is not None:
                        self.power_state = state
                        self.last_status = time.monotonic()
                        delay = 1
            except (OSError, serial.SerialException, TimeoutError, ValueError) as exc:
                log.warning("Serial unavailable: %s", exc)
            finally:
                self.writer = None
                self.last_status = 0
                self.power_state = None
                if writer:
                    writer.close()
            await asyncio.sleep(delay)
            delay = min(delay * 2, 30)

    async def pulse(self, writer):
        if writer is None or writer is not self.writer or writer.is_closing():
            self.pulsing = False
            return
        try:
            writer.write(b"BTN_PWR_ON\n")
            await writer.drain()
            await asyncio.sleep(PULSE)
        finally:
            try:
                writer.write(b"BTN_PWR_OFF\n")
                await writer.drain()
            except (OSError, RuntimeError) as exc:
                log.error("Could not release power output: %s", exc)
            self.pulsing = False

    async def session(self, client):
        await client.publish(AVAIL, "offline", qos=1, retain=True)
        # Remove the retained discovery entry from the previous button version.
        await client.publish(OLD_DISCOVERY, b"", qos=1, retain=True)
        await client.publish(DISCOVERY, json.dumps(CONFIG), qos=1, retain=True)
        await client.subscribe(COMMAND, qos=0)

        async def availability():
            previous = "offline"
            previous_state = None
            while True:
                current = "online" if self.ready() else "offline"
                state = self.power_state
                if state is not None and time.monotonic() - self.last_status < STALE and state != previous_state:
                    await client.publish(STATE, "ON" if state else "OFF", qos=1, retain=True)
                    previous_state = state
                if current != previous:
                    await client.publish(AVAIL, current, qos=1, retain=True)
                    previous = current
                await asyncio.sleep(0.1)

        async def commands():
            async for message in client.messages:
                desired = {b"ON": True, b"OFF": False}.get(message.payload)
                if (message.retain or desired is None or not self.ready()
                        or desired == self.power_state):
                    continue
                self.locked_until = time.monotonic() + COOLDOWN
                self.pulsing = True
                writer = self.writer
                # Release the output even if MQTT fails or the process is stopped.
                try:
                    await client.publish(AVAIL, "offline", qos=1, retain=True)
                except BaseException:
                    self.pulsing = False
                    raise
                try:
                    await self.pulse(writer)
                except (OSError, RuntimeError) as exc:
                    log.error("Serial pulse failed: %s", exc)

        tasks = [asyncio.create_task(availability()), asyncio.create_task(commands())]
        try:
            done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for task in done:
                task.result()
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            try:
                await client.publish(AVAIL, "offline", qos=1, retain=True)
            except aiomqtt.MqttError:
                pass

    async def mqtt_loop(self):
        delay = 1
        while True:
            try:
                will = aiomqtt.Will(AVAIL, "offline", qos=1, retain=True)
                tls = (ssl.create_default_context(cafile=os.getenv("MQTT_CA_FILE") or None)
                       if os.getenv("MQTT_TLS", "false").lower() == "true" else None)
                async with aiomqtt.Client(
                    hostname=os.environ["MQTT_HOST"],
                    port=int(os.getenv("MQTT_PORT", "1883")),
                    username=os.getenv("MQTT_USERNAME") or None,
                    password=os.getenv("MQTT_PASSWORD") or None,
                    identifier=DEVICE,
                    will=will,
                    tls_context=tls,
                    timeout=10,
                ) as client:
                    log.info("MQTT connected")
                    delay = 1
                    await self.session(client)
            except aiomqtt.MqttError as exc:
                log.warning("MQTT unavailable: %s", exc)
            await asyncio.sleep(delay + random.random())
            delay = min(delay * 2, 30)


async def main():
    if PULSE > COOLDOWN:
        raise ValueError("PULSE_SECONDS must not exceed DEBOUNCE_SECONDS")
    bridge = Bridge()
    stop = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(sig, stop.set)
    tasks = [asyncio.create_task(bridge.serial_loop()), asyncio.create_task(bridge.mqtt_loop()),
             asyncio.create_task(stop.wait())]
    try:
        done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        for task in done:
            task.result()
    finally:
        for task in tasks:
            task.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)


if __name__ == "__main__":
    asyncio.run(main())
