"""Connects this Mac (or any computer with Bluetooth) to every test board that advertises, and stays connected.

    pip install bleak
    python mac.py [board ...]     e.g. python mac.py slot-1a2b slot-3c4d
"""
import asyncio
import sys

from bleak import BleakClient, BleakScanner


async def hold(device):
    while True:
        lost = asyncio.Event()
        try:
            async with BleakClient(device, disconnected_callback=lambda _: lost.set()):
                print(device.name, "connected", flush=True)
                await lost.wait()
            print(device.name, "lost its link, connecting again", flush=True)
        except Exception as error:
            print(device.name, "did not connect:", error, flush=True)
            await asyncio.sleep(1)


async def main(wanted):
    found = await BleakScanner.discover(timeout=5, return_adv=True)
    boards = {}
    for device, advertisement in found.values():
        name = advertisement.local_name or device.name or ""
        if name in wanted or (not wanted and name.startswith("slot-")):
            boards[name] = device
    print("found:", ", ".join(sorted(boards)) or "no boards, run `adv` on them first", flush=True)
    await asyncio.gather(*(hold(device) for device in boards.values()))


try:
    asyncio.run(main(sys.argv[1:]))
except KeyboardInterrupt:
    pass
