#!/usr/bin/python3 -I
"""A stand-in for rigctld 4.6.2's raw send, for tests of draws-txmeter.

    fake-rigctld-meter.py PORTFILE LOGFILE

Listens on 127.0.0.1, on a free port it writes to PORTFILE. Logs every line it
receives to LOGFILE, and for each +W line a second line "WIRE <hex>": the bytes
Hamlib's send_cmd parse would put on the serial port (tests/rigctl_parse.c,
send_cmd: strtol(p + 1) until it stops advancing). An argument whose last byte
is not followed by a non-digit is logged "WIRE overrun": Hamlib would read past
its end.

Answers "+W ARG N" in rigctld's extended form: "send_cmd_rx: ARG N", then
"Reply: " and the reply, then "RPRT 0". The reply to each opcode is set by
FAKE_F7 and FAKE_BD (hex bytes, e.g. "ff" or "52 13"; empty for none). Fewer
bytes than N gives no reply, as Hamlib's read times out and drops them. A
reply with any byte 0x80 or above is written "\\0xNN... count"; otherwise as
text up to the first 0x00 (hasbinary, isascii). FAKE_RPRT sets the RPRT number
(default 0). FAKE_SILENT=1 answers nothing, as rigctld on RIG_EIO. Anything
else gets RPRT -11.
"""

import os
import socket
import sys
import threading

REPLY = {0xF7: os.environ.get("FAKE_F7", "ff"), 0xBD: os.environ.get("FAKE_BD", "00")}
RPRT = os.environ.get("FAKE_RPRT", "0")
SILENT = os.environ.get("FAKE_SILENT") == "1"


def hamlib_parse(arg):
    """The bytes Hamlib 4.6.2's send_cmd makes of a "\\0x.." argument, or None on overrun."""
    out, i = [], 0
    while True:
        j = i + 1
        if j > len(arg):
            return None  # strtol would read past the terminating NUL
        k = j
        if arg[k:k + 2].lower() == "0x" and k + 2 < len(arg) and arg[k + 2] in "0123456789abcdefABCDEF":
            k += 2
            while k < len(arg) and arg[k] in "0123456789abcdefABCDEF":
                k += 1
            out.append(int(arg[j:k], 16) & 0xFF)
        elif k < len(arg) and arg[k].isdigit():
            while k < len(arg) and arg[k].isdigit():
                k += 1
            out.append(int(arg[j:k]) & 0xFF)
        else:
            return bytes(out)  # no conversion: the loop stops
        i = k


def serve(conn, log):
    r = conn.makefile("r", encoding="latin-1", newline="\n")
    for line in r:
        line = line.rstrip("\n")
        parts = line.split()
        wire = None
        if len(parts) == 3 and parts[0] == "+W":
            wire = hamlib_parse(parts[1])
        with open(log, "a") as f:
            f.write(line + "\n")
            if len(parts) == 3 and parts[0] == "+W":
                f.write("WIRE " + ("overrun" if wire is None else wire.hex(" ")) + "\n")
        if SILENT:
            continue
        if wire is None or not parts[2].isdigit():
            conn.sendall(b"RPRT -11\n")
            continue
        n = int(parts[2])
        reply = bytes.fromhex(REPLY.get(wire[-1] if wire else -1, ""))
        out = f"send_cmd_rx: {parts[1]} {parts[2]}\nReply: ".encode("latin-1")
        if len(reply) >= n and n > 0:
            got = reply[:n]
            if any(b >= 0x80 for b in got):
                out += "".join(f"\\0x{b:02X}" for b in got).encode() + f" {n}\n".encode()
            else:
                out += got.split(b"\x00")[0] + b"\n"
        out += f"RPRT {RPRT}\n".encode()
        conn.sendall(out)
    conn.close()


def main():
    portfile, log = sys.argv[1], sys.argv[2]
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", 0))
    s.listen(4)
    with open(portfile + ".tmp", "w") as f:
        f.write(str(s.getsockname()[1]))
    os.replace(portfile + ".tmp", portfile)
    while True:
        conn, _ = s.accept()
        threading.Thread(target=serve, args=(conn, log), daemon=True).start()


if __name__ == "__main__":
    main()
