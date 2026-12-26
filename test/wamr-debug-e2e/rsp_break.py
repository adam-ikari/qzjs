#!/usr/bin/env python3
"""Bare GDB-RSP client: set breakpoints -> continue -> assert a hit.

WAMR debug-interp debugs wasm modules. This script does not parse DWARF -- the
addresses are passed in by the caller (test_wamr_debug_rsp.sh, read out with
llvm-dwarfdump), PC encoded as `offset | (WasmObj << 62)`, i.e. the absolute
file offset.

Usage: rsp_break.py <port> <hex-addr> [<hex-addr> ...] [--timeout S]
Exit code 0 = reason:breakpoint hit at least once; 1 = no hit / protocol error.
"""
import socket
import sys
import time

WASMOBJ_SHIFT = 62


def parse_args(argv):
    addrs, timeout = [], 20.0
    i = 0
    while i < len(argv):
        if argv[i] == "--timeout":
            timeout = float(argv[i + 1]); i += 2
        else:
            addrs.append(int(argv[i], 16)); i += 1
    return addrs, timeout


class Rsp:
    def __init__(self, port, timeout):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=timeout)
        self.s.settimeout(timeout)
        self.buf = bytearray()
        self.deadline = time.time() + timeout

    def _read(self, wait):
        self.s.settimeout(wait)
        try:
            while True:
                b = self.s.recv(4096)
                if not b:
                    break
                self.buf.extend(b)
        except socket.timeout:
            pass

    def packets(self, flush=True):
        d = bytes(self.buf); out = []; i = 0
        while i < len(d):
            if d[i:i + 1] == b'+':
                i += 1; continue
            if d[i:i + 1] == b'$':
                h = d.find(b'#', i)
                if h < 0:
                    break
                out.append(d[i + 1:h].decode(errors='replace')); i = h + 3
            else:
                i += 1
        if flush:
            self.buf.clear()
        return out

    def send(self, payload, wait=0.6):
        msg = "$%s#%02x" % (payload, sum(payload.encode()) & 0xff)
        self.s.sendall(msg.encode())
        time.sleep(0.1)
        self._read(wait)

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass


def main():
    if len(sys.argv) < 3:
        print("usage: rsp_break.py <port> <hex-addr> [...]", file=sys.stderr)
        return 2
    port = int(sys.argv[1])
    addrs, timeout = parse_args(sys.argv[2:])
    rsp = Rsp(port, timeout)
    try:
        rsp._read(1.5)                       # first stop (reason:trace) or nothing
        rsp.send("?")
        rsp.send("Hc-1")
        set_ok = True
        for a in addrs:
            rsp.send("Z0,%x,1" % a, wait=0.4)
            if "OK" not in rsp.packets():
                set_ok = False
        rsp.send("c", wait=0.5)
        hit = None
        exited = False
        while time.time() < rsp.deadline:
            for p in rsp.packets():
                if "reason:breakpoint" in p:
                    hit = p; break
                if p.startswith("W") or p.startswith("X"):
                    exited = True; break
            if hit or exited:
                break
            rsp._read(1.0)
        if hit:
            print("HIT %s" % hit)
            return 0
        print("MISS (breakpoints set=%s, exited=%s)" % (set_ok, exited), file=sys.stderr)
        return 1
    finally:
        rsp.close()


if __name__ == "__main__":
    sys.exit(main())
