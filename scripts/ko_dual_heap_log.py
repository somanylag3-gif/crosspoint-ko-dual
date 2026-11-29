"""CrossPoint KO Dual: record the device's serial log for heap measurements.

Writes every serial line, with a PC timestamp, to a log file and echoes the MEM/DIAG/reader lines.
Commands are sent by appending lines such as `CMD:MEM` or `CMD:ESPNOW_ON` to the command file
(default: <log>.cmd); each new line is sent once. A line `MARK <text>` is not sent to the device:
it writes a `=== MARK <text>` line into the log so measurement points are easy to find later.

    .venv\\Scripts\\python scripts\\ko_dual_heap_log.py COM6 .pio\\logs\\heap-x4.log

`--reset` reboots the device once after connecting, so the log starts at boot.
Reconnects after the device reboots. Stop with Ctrl+C or by appending `QUIT` to the command file.
"""

import sys
import time
from datetime import datetime
from pathlib import Path

import serial

ECHO_TAGS = ("[MEM]", "[DIAG]", "MEM", "DIAG", "ERR", "Guru", "abort", "panic", "reset")


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    args = [a for a in sys.argv[1:] if a != "--reset"]
    reset_on_start = "--reset" in sys.argv[1:]
    if len(args) < 2:
        print(__doc__)
        return 2
    port, log_path = args[0], Path(args[1])
    cmd_path = Path(args[2]) if len(args) > 2 else log_path.with_suffix(".cmd")
    log_path.parent.mkdir(parents=True, exist_ok=True)
    cmd_path.touch()
    # utf-8-sig: Windows PowerShell's Add-Content -Encoding utf8 starts the file with a BOM.
    sent = len(cmd_path.read_text(encoding="utf-8-sig").splitlines())  # ignore commands from an earlier run

    with log_path.open("a", encoding="utf-8") as log:

        def write(line: str) -> None:
            stamped = f"{datetime.now().strftime('%H:%M:%S.%f')[:-3]} {line}"
            log.write(stamped + "\n")
            log.flush()
            if line.startswith("===") or any(tag in line for tag in ECHO_TAGS):
                print(stamped, flush=True)

        write(f"=== logger start port={port} cmd_file={cmd_path}")
        ser = None
        buf = b""
        while True:
            if ser is None:
                try:
                    # Open without touching DTR/RTS: on the ESP32 USB-Serial/JTAG port they drive reset/boot.
                    ser = serial.Serial()
                    ser.port, ser.baudrate, ser.timeout = port, 115200, 0.2
                    ser.dtr = False
                    ser.rts = False
                    ser.open()
                    write("=== serial connected")
                    if reset_on_start:
                        # USB-Serial/JTAG: RTS high with DTR low holds the chip in reset; releasing it reboots
                        # into the firmware (not download mode), so the boot log is captured from the start.
                        reset_on_start = False
                        ser.rts = True
                        time.sleep(0.1)
                        ser.rts = False
                        write("=== reset pulse sent")
                        ser.close()
                        ser = None
                        time.sleep(1.5)
                        continue
                except serial.SerialException:
                    time.sleep(1)
                    continue

            try:
                lines = cmd_path.read_text(encoding="utf-8-sig").splitlines()
            except OSError:  # the command file is being written right now; read it on the next pass
                lines = []
            if len(lines) < sent:
                lines = []
            for cmd in lines[sent:]:
                cmd = cmd.strip()
                if not cmd:
                    continue
                if cmd == "QUIT":
                    write("=== logger stop")
                    return 0
                if cmd.startswith("MARK"):
                    write(f"=== {cmd}")
                    continue
                write(f"=== send {cmd}")
                try:
                    ser.write((cmd + "\n").encode())
                except serial.SerialException:
                    pass
            if lines:
                sent = len(lines)

            try:
                chunk = ser.read(4096)
            except serial.SerialException:
                write("=== serial lost (device reboot or unplug); reconnecting")
                try:
                    ser.close()
                except serial.SerialException:
                    pass
                ser = None
                buf = b""
                continue
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                write(raw.decode("utf-8", errors="replace").rstrip("\r"))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
