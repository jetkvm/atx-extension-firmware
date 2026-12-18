import asyncio
import importlib.util
import sys
import time
import types
import unittest
from pathlib import Path
from unittest.mock import patch

# Test bridge logic without a broker, serial device or installed dependencies.
stubs = {name: types.ModuleType(name) for name in ("aiomqtt", "serial", "serial_asyncio")}
spec = importlib.util.spec_from_file_location("atx_bridge", Path(__file__).with_name("bridge.py"))
module = importlib.util.module_from_spec(spec)
with patch.dict(sys.modules, stubs):
    spec.loader.exec_module(module)


class Writer:
    def __init__(self):
        self.data = []

    def is_closing(self):
        return False

    def write(self, data):
        self.data.append(data)

    async def drain(self):
        pass


class BridgeTests(unittest.IsolatedAsyncioTestCase):
    async def test_availability(self):
        bridge = module.Bridge()
        self.assertFalse(bridge.ready())
        bridge.writer = Writer()
        bridge.power_state = False
        bridge.last_status = time.monotonic()
        self.assertTrue(bridge.ready())
        bridge.locked_until = time.monotonic() + 10
        self.assertFalse(bridge.ready())
        bridge.locked_until = 0
        bridge.last_status = time.monotonic() - module.STALE - 1
        self.assertFalse(bridge.ready())

    def test_only_power_led_bit_matters(self):
        on = b"0000" if module.POWER_LED_ACTIVE_LOW else b"0100"
        off = b"0100" if module.POWER_LED_ACTIVE_LOW else b"0000"
        self.assertIs(module.power_from_status(on), True)
        self.assertIs(module.power_from_status(off), False)
        self.assertEqual(module.power_from_status(on), module.power_from_status(
            bytes([ord("1"), on[1], ord("1"), ord("1")])))
        self.assertIsNone(module.power_from_status(b"invalid"))

    async def test_cancel_releases_power(self):
        bridge = module.Bridge()
        writer = bridge.writer = Writer()
        bridge.pulsing = True
        task = asyncio.create_task(bridge.pulse(writer))
        await asyncio.sleep(0)
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await task
        self.assertEqual(writer.data, [b"BTN_PWR_ON\n", b"BTN_PWR_OFF\n"])
        self.assertFalse(bridge.pulsing)

    async def test_replaced_writer_does_not_pulse(self):
        bridge = module.Bridge()
        old = Writer()
        bridge.writer = Writer()
        bridge.pulsing = True
        await bridge.pulse(old)
        self.assertEqual(old.data, [])
        self.assertFalse(bridge.pulsing)


if __name__ == "__main__":
    unittest.main()
