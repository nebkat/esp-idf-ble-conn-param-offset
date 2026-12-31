"""Runs the README's tests by itself and prints a table for each.

    pip install pyserial bleak

    python reproduce.py boards PORT_A PORT_B [links]
        Test 1. Board B connects to board A over and over, and A asks for new parameters each time.

    python reproduce.py computer PORT
        Test 2. This computer connects to the board, which names each offset in turn on a link of its own.
        On a Mac, connect a Bluetooth mouse first.

Everything the boards print goes to reproduce.log.
"""
import asyncio
import collections
import re
import sys
import threading
import time

import serial

INTERVAL_MS = 15
POSITIONS = 12  # of 1.25 ms in 15 ms
NO_OFFSET = "none"


class Board:
    def __init__(self, port, log):
        self.port = serial.Serial(port, 115200, timeout=0.1)
        self.log = log
        self.lines = []
        self.changed = threading.Condition()
        threading.Thread(target=self.read, daemon=True).start()
        self.restart()
        self.name = self.command("status", r"this board is (slot-\w+)")[1]

    def read(self):
        pending = b""
        while True:
            pending += self.port.read(4096)
            *lines, pending = pending.split(b"\n")
            for line in lines:
                text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", line.decode(errors="replace")).strip()
                self.log.write(f"{time.time():.3f} {self.port.port} {text}\n")
                with self.changed:
                    self.lines.append(text)
                    self.changed.notify_all()

    def wait(self, pattern, start, timeout=10):
        """The first match in the lines from start on, or None."""
        end = time.monotonic() + timeout
        with self.changed:
            while True:
                for line in self.lines[start:]:
                    if match := re.search(pattern, line):
                        return match
                if time.monotonic() >= end:
                    return None
                self.changed.wait(max(0.01, end - time.monotonic()))

    def command(self, text, pattern, timeout=10):
        start = len(self.lines)
        self.port.write(f"{text}\r".encode())
        match = self.wait(pattern, start, timeout)
        if match is None:
            sys.exit(f"{self.port.port}: no answer to `{text}`, see reproduce.log")
        return match

    def restart(self):
        start = len(self.lines)
        self.port.write(b"\rrestart\r")
        if self.wait(r"this board is", start) is None:
            sys.exit(f"{self.port.port}: the board did not restart, is the test program on it?")
        time.sleep(0.5)

    def request(self, link):
        """Asks for new parameters. Returns the offset named, how far the link moved, and the status."""
        start = len(self.lines)
        status = self.command(f"request {link} {INTERVAL_MS}", r"(?:finished: status|request failed:) (0x\w+)")[1]
        time.sleep(0.2)
        named = self.wait(r"sent a request for .*slots: (\w+)", start, 0)
        moved = self.wait(r"link moves by (\d+) slots", start, 0)
        return named and named[1], moved and moved[1], status

    def ping(self, link, size):
        """The slowest answer in ms, or None if the link was lost."""
        match = self.command(f"ping {link} 2 {size}", r"slowest (\d+) ms(, then failed)?", 45)
        return None if match[2] else int(match[1])


def boards(a, b, links):
    print(f"{a.name} asks, {b.name} is the central, no other links\n\n| Link | Offset named | Link moved by |\n|---|---|---|")
    count = collections.Counter()
    for i in range(links):
        a.restart()
        a.command("adv", r"slot-\w+: 0x0")
        start = len(a.lines)
        b.command(f"connect {INTERVAL_MS} {a.name}", r"connected as central|failed|no board", 15)
        connected = a.wait(r"\[(\d+)\] connected as peripheral", start)
        if connected is None:
            print(f"| {i + 1} | did not connect | |", flush=True)
            continue
        time.sleep(0.5)
        named, moved, _ = a.request(connected[1])
        start = len(b.lines)
        a.command(f"drop {connected[1]}", "disconnected")
        b.wait("disconnected", start)
        print(f"| {i + 1} | {named} | {moved} |", flush=True)
        count["links"] += 1
        count["named"] += named not in (None, NO_OFFSET)
        count["followed"] += named == moved
    print(f"\n{count['named']} of {count['links']} requests named an offset, and the link moved there {count['followed']} times")


async def computer(board):
    from bleak import BleakClient, BleakScanner

    print(f"this computer connects to {board.name}\n\n| Offset named | Link moved by | 20 bytes, slowest | 240 bytes, slowest |\n|---|---|---|---|")
    board.command("adv", r"slot-\w+: 0x0")
    device = await BleakScanner.find_device_by_name(board.name, timeout=15)
    if device is None:
        sys.exit("this computer does not see the board")
    for offset in ["auto", NO_OFFSET, *range(POSITIONS)]:
        start = len(board.lines)
        async with BleakClient(device):
            connected = await asyncio.to_thread(board.wait, r"\[(\d+)\] connected as peripheral", start)
            await asyncio.sleep(1.5)
            board.command(f"slots {offset}", "slots")
            named, moved, status = await asyncio.to_thread(board.request, connected[1])
            label = f"{named} (the controller's own)" if offset == "auto" else named
            if status != "0x0":
                print(f"| {label} | refused, {status} | | |", flush=True)
                continue
            short, long = [await asyncio.to_thread(board.ping, connected[1], size) for size in (20, 240)]
            print(f"| {label} | {moved} | {short} ms | {long} ms |", flush=True)
        await asyncio.sleep(1)
    board.command("slots auto", "slots")


def main():
    mode, *arguments = sys.argv[1:] or [""]
    with open("reproduce.log", "w", buffering=1) as log:
        if mode == "boards" and len(arguments) in (2, 3):
            a, b = (Board(port, log) for port in arguments[:2])
            boards(a, b, int(arguments[2]) if len(arguments) == 3 else 10)
        elif mode == "computer" and len(arguments) == 1:
            asyncio.run(computer(Board(arguments[0], log)))
        else:
            sys.exit(__doc__)


main()
