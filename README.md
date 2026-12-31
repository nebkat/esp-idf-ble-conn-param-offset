# ESP32-S3 names an anchor point offset in every connection parameter request

When an ESP32-S3 peripheral asks for new connection parameters, its Bluetooth controller fills in `Offset0` of the `LL_CONNECTION_PARAM_REQ`, even when that link is the only thing it is doing. The central moves the link there, without the peripheral knowing what else the central has at that position. On a Mac with a Bluetooth mouse this can stall the link for seconds at a time.

This program shows the offsets in each request, and can replace them. It runs on one or two ESP32-S3 boards, both with the same firmware, controlled by a script or from a serial console.

An offset counts in steps of 1.25 ms from where the link is now. The console calls them slots: a link with a 15 ms interval has 12, 0 to 11, and a request can name up to 6, best first.

Reported upstream as [espressif/esp-idf#19839](https://github.com/espressif/esp-idf/issues/19839), with an option that avoids it in [espressif/esp-idf#19840](https://github.com/espressif/esp-idf/pull/19840).

## Flash

Flash both boards from the browser in one click with [ESP Web Toolkit](https://nebkat.github.io/esp-web-toolkit/#/oneclick?bundle=https%3A%2F%2Fraw.githubusercontent.com%2Fnebkat%2Fesp-idf-ble-conn-param-offset%2Fbundle%2Fble-conn-param-offset-esp32s3.zip) (Chrome or Edge), and use its [Monitor](https://nebkat.github.io/esp-web-toolkit/#/monitor) as the console, with one tab for each board.

Or flash an image from the [latest release](https://github.com/nebkat/esp-idf-ble-conn-param-offset/releases/latest), or build it with ESP-IDF v6.1.1:

```
idf.py set-target esp32s3
idf.py -p PORT flash monitor
```

The console is on the chip's own USB port. `sdkconfig.defaults` says how to move it to a UART.

## Run the tests with a script

```
pip install pyserial bleak
python reproduce.py boards PORT_A PORT_B
python reproduce.py computer PORT
```

- `boards` needs two boards and runs test 1: a new link each time, with the offset the controller names and how far the link moves.
- `computer` needs one board and a computer with Bluetooth. It names each offset in turn on a new link and times the answers, which on a Mac with a Bluetooth mouse connected is test 2.

`computer`, on a Mac with macOS 26.5 and a Logitech MX Vertical connected:

| Offset named | Link moved by | 20 bytes, slowest | 240 bytes, slowest |
|---|---|---|---|
| 6 (the controller's own) | 6 | 44 ms | 45 ms |
| none | 0 | 30 ms | 44 ms |
| 0 | 0 | 44 ms | 44 ms |
| 1 | 1 | 30 ms | 45 ms |
| 2 | 2 | 59 ms | 59 ms |
| 3 | 3 | 45 ms | 60 ms |
| **4** | **4** | **44 ms** | **3830 ms** |
| 5 | refused, 0x23b | | |
| 6 | 6 | 59 ms | 45 ms |
| 7 | 7 | 45 ms | 60 ms |
| 8 | 8 | 44 ms | 45 ms |
| 9 | 9 | 44 ms | 30 ms |
| **10** | **10** | **45 ms** | **2415 ms** |
| 11 | refused, 0x23b | | |

The Mac refuses 5 and 11, which are the mouse's own. In the ones just before them, 4 and 10, long messages stall.

The tests can also be done by hand, as below.

## Test 1: a single link, nothing else running

1. Board A: `adv`
2. Board B: `connect 15`
3. Board A: `request 1 15`, with the number that `status` gives for the link

The request names an offset, and the link moves to it:

```
[1] connected as peripheral, interval 15.00 ms
[1] sent a request for 15.00 ms, slots: 4
[1] link moves by 4 slots, interval 15.00 ms, at event 88
```

This happened for the first request on each of 59 new links. The offset stays nearly the same until the board restarts: over 9 links with a restart before each, it was 0, 1, 4, 6, 8 or 10.

`survey 1` makes 50 requests on one link and counts the offsets. In one run all 50 named one, alternating between 0 and 9, and the link moved to the named one 25 times.

`slots none` makes later requests name no offset (0xFFFF), and `slots auto` goes back to what the controller does.

## Test 2: a Mac stalls the link just before its mouse

With a real Bluetooth mouse connected to the Mac, one board is enough: skip to step 3. Otherwise board B acts as the mouse. Close the Bluetooth pane of System Settings first: the pairing request doesn't show while it is open.

1. Board B: `mouse on`, which restarts it, then `adv`
2. Mac: connect to `mouse-xxxx` from an app such as LightBlue, and accept the pairing request
3. Board A: `adv`
4. Mac: `pip install bleak`, then `python mac.py`, which connects to board A
5. Board A, with the link's number for 1: `slots 3`, `request 1 15`, `ping 1 5`, then `ping 1 5 240`

Counted from where the Mac first puts the link, it refuses slot 4, the mouse's own, but accepts slot 3, just before it:

| Offset in the request | Links | Messages up to 60 bytes | 240-byte messages |
|---|---|---|---|
| Just before the mouse's | 4 | 30 ms | About 3.8 s |
| Another accepted one, or none | 3 | 30 ms | 30 ms |

3.8 s is 256 connection events at 15 ms. This was with macOS 26.5. A Logitech MX Vertical in place of board B stalls the link in the same way, in slot 4 instead of 3 and from about 90 bytes. Next to an ordinary peripheral, with board B at `mouse off` and 15 ms, nothing stalls.

Afterwards, remove `mouse-xxxx` from the Mac's Bluetooth settings.

## The same on an iPad and an Android phone

With board B paired as the mouse, an app connected to board A, and the link moved through all 12 slots at 15 ms, nothing stalled:

| | Mouse interval | Slots it moved the link to | 240 bytes, slowest |
|---|---|---|---|
| iPad (iPadOS 26.7.1) | 15 ms | all but the mouse's own | 59 ms |
| Samsung phone (Android 17) | 7.5 ms | all but the mouse's own two and the ones just before them | 89 ms |

## Commands

| Command | |
|---|---|
| `status` | this board's name and its links |
| `adv [off]` | let centrals connect |
| `connect [ms] [board]` | connect to another board as its central, at 30 ms unless given |
| `drop <link>` | disconnect |
| `slots auto` | later requests go out as the controller fills them (the default) |
| `slots none` | later requests name no offset |
| `slots 4 8` | later requests name these, best first |
| `request <link> [ms] [latency]` | ask for new parameters |
| `survey <link> [requests]` | make many requests as the controller fills them, and count the offsets |
| `ping <link> [seconds] [bytes]` | send short requests, or ones of that many bytes, and time the answers |
| `sweep <link> [seconds] [bytes]` | move the link one slot at a time and ping at each position |
| `mouse on`, `mouse off` | act as a Bluetooth mouse, after a restart |
| `restart` | restart this board |

## How it works

The controller has no API for the offsets, so [`controller.c`](main/controller.c) wraps two of its functions at link time: `r_llc_llcp_send_eco`, which sends the request, and `r_lld_con_param_update`, which moves the link. That ties it to the controller library in ESP-IDF v6.1.1, `lib_esp32c3_family` at 0a08c4b32.
