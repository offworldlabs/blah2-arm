#!/usr/bin/env python3
"""Smoke probe for the IQ stream protocol (docs/iq-stream.md), stdlib only.

Probe an already running server:
  iq-stream-probe.py [--host H] [--port P] [--fs HZ] [--fc HZ]
                     [--expect data|error|error:CODE] [--timeout S]

Start the server too, stop it, and check the stop:
  iq-stream-probe.py --spawn [--stop stdin-eof|sigterm|ctrl-break]
                     [--stop-within S] [--no-window] ... -- SERVER_CMD...

Connects (retrying until --timeout), sends one HELLO, validates the first
message and prints one JSON line: kind data, error or failure. Exit 0 if it is
the expected answer (data also needs DATA fs and fc equal to --fs and --fc),
1 if not, 2 on bad arguments. With --spawn it also needs the server's status
lines (one JSON object per LF-terminated line) to show a state other than
"stopped" first (the server is listening) and to end with "stopped" and exit
code 0 within --stop-within seconds of the stop.
--no-window starts the server without a console window (Windows, stdin-eof).
"""
import argparse
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import threading
import time

WINDOWS = sys.platform == "win32"
ERROR_NAMES = {1: "busy", 2: "api-missing", 3: "api-error", 4: "no-device",
               5: "bad-settings", 6: "device-error"}
MAX_SAMPLES = 262144


def read_exact(sock, n, deadline):
    buf = b""
    while len(buf) < n:
        sock.settimeout(max(deadline - time.monotonic(), 0.01))
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ValueError("connection closed after %d of %d bytes" % (len(buf), n))
        buf += chunk
    return buf


def probe(args):
    deadline = time.monotonic() + args.timeout
    while True:
        try:
            sock = socket.create_connection((args.host, args.port), timeout=1)
            break
        except OSError as e:
            if time.monotonic() >= deadline:
                return {"kind": "failure", "reason": "cannot connect: %s" % e}
            time.sleep(0.1)
    with sock:
        try:
            hello = struct.pack("<IIiiiiiBBH", args.fs, args.fc, -60, 0, 40, 40, 4, 1, 1, 0)
            sock.sendall(struct.pack("<4sHHII", b"RIQS", 1, 1, len(hello), 0) + hello)
            magic, version, mtype, length, reserved = struct.unpack(
                "<4sHHII", read_exact(sock, 16, deadline))
            if (magic, version, reserved) != (b"RIQS", 1, 0):
                raise ValueError("bad header %r version %d reserved %d" % (magic, version, reserved))
            if mtype == 3:
                if not 48 <= length <= 48 + 8 * MAX_SAMPLES:
                    raise ValueError("bad DATA payload_len %d" % length)
                payload = read_exact(sock, length, deadline)
                seq, fs, fc, channels, fmt, n, _flags = struct.unpack_from("<QIIHHII", payload)
                gen = struct.unpack_from("<I", payload, 44)[0]
                if length != 48 + 8 * n or n > MAX_SAMPLES or channels != 2 or fmt != 1:
                    raise ValueError("bad DATA header: n_samples %d channels %d format %d" % (n, channels, fmt))
                return {"kind": "data", "seq": seq, "fs": fs, "fc": fc, "channels": channels,
                        "format": fmt, "n_samples": n, "tune_generation": gen}
            if mtype == 4:
                if not 4 <= length <= 1028:
                    raise ValueError("bad ERROR payload_len %d" % length)
                payload = read_exact(sock, length, deadline)
                code = struct.unpack_from("<I", payload)[0]
                return {"kind": "error", "code": code, "name": ERROR_NAMES.get(code, "unknown"),
                        "detail": payload[4:].decode("utf-8")}
            raise ValueError("unexpected message type %d" % mtype)
        except (OSError, ValueError, struct.error) as e:
            return {"kind": "failure", "reason": str(e)}


def matches(answer, args):
    kind, _, code = args.expect.partition(":")
    if answer["kind"] != kind:
        return False
    if kind == "data":
        return answer["fs"] == args.fs and answer["fc"] == args.fc
    return not code or answer["code"] == int(code)


def spawn(args, cmd):
    flags = 0
    if WINDOWS:
        if args.stop == "ctrl-break":
            import ctypes
            ctypes.windll.kernel32.AllocConsole()  # fails harmlessly when a console exists
            flags = subprocess.CREATE_NEW_PROCESS_GROUP
        if args.no_window:
            flags |= subprocess.CREATE_NO_WINDOW
    child = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, creationflags=flags)
    lines, up, ready = [], [], threading.Event()

    def read_status():
        for line in iter(child.stdout.readline, b""):
            lines.append(line)
            try:
                if json.loads(line)["state"] != "stopped":
                    up.append(line)
                    ready.set()
            except (ValueError, KeyError, TypeError):
                pass
        ready.set()

    reader = threading.Thread(target=read_status, daemon=True)
    reader.start()
    summary = {"probe": None, "states": [], "stop": args.stop, "stopped_after_s": None, "exit_code": None}
    problems = []
    try:
        if not ready.wait(args.timeout):
            problems.append("no status line within %gs" % args.timeout)
        elif not up:
            try:
                code = child.wait(5)
            except subprocess.TimeoutExpired:
                code = None
            problems.append("server ended before it was listening, exit code %s" % code)
        else:
            summary["probe"] = probe(args)
            if not matches(summary["probe"], args):
                problems.append("probe answer is not %s" % args.expect)
        stop_at = time.monotonic()
        if args.stop == "stdin-eof":
            child.stdin.close()
        elif args.stop == "sigterm":
            child.send_signal(signal.SIGTERM)
        else:
            child.send_signal(signal.CTRL_BREAK_EVENT)
        try:
            summary["exit_code"] = child.wait(args.stop_within)
            summary["stopped_after_s"] = round(time.monotonic() - stop_at, 3)
        except subprocess.TimeoutExpired:
            problems.append("no exit within %gs of the stop" % args.stop_within)
    finally:
        if child.poll() is None:
            child.kill()
            child.wait()
        reader.join(5)
    states = []
    for line in lines:
        try:
            if not line.endswith(b"\n") or b"\r" in line:
                raise ValueError("not LF-terminated")
            state = json.loads(line)["state"]
        except (ValueError, KeyError, TypeError):
            problems.append("bad status line %r" % line)
            continue
        if not states or states[-1] != state:
            states.append(state)
    summary["states"] = states
    if "stopped" not in states:
        problems.append("no stopped state")
    if summary["exit_code"] not in (None, 0):
        problems.append("exit code %s" % summary["exit_code"])
    if problems:
        summary["failure"] = "; ".join(problems)
    return summary, not problems


def main():
    argv = sys.argv[1:]
    cmd = []
    if "--" in argv:
        i = argv.index("--")
        argv, cmd = argv[:i], argv[i + 1:]
    p = argparse.ArgumentParser(description="IQ stream smoke probe")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=30120)
    p.add_argument("--fs", type=int, default=2000000)
    p.add_argument("--fc", type=int, default=503000000)
    p.add_argument("--expect", default="data")
    p.add_argument("--timeout", type=float, default=10)
    p.add_argument("--spawn", action="store_true")
    p.add_argument("--stop", choices=["stdin-eof", "sigterm", "ctrl-break"], default="stdin-eof")
    p.add_argument("--stop-within", type=float, default=2)
    p.add_argument("--no-window", action="store_true")
    args = p.parse_args(argv)
    kind, _, code = args.expect.partition(":")
    if kind not in ("data", "error") or (code and (kind != "error" or not code.isdigit())):
        p.error("--expect must be data, error or error:CODE")
    if bool(cmd) != args.spawn:
        p.error("--spawn needs a server command after --, and the command needs --spawn")
    if args.stop == "ctrl-break" and not WINDOWS or args.stop == "sigterm" and WINDOWS:
        p.error("--stop %s is not available on this OS" % args.stop)
    if args.no_window and not (WINDOWS and args.stop == "stdin-eof"):
        p.error("--no-window is for Windows with --stop stdin-eof")
    if args.spawn:
        summary, ok = spawn(args, cmd)
        print(json.dumps(summary), flush=True)
        if not ok:
            print("probe failed: %s" % summary["failure"], file=sys.stderr)
        return 0 if ok else 1
    answer = probe(args)
    print(json.dumps(answer), flush=True)
    return 0 if matches(answer, args) else 1


if __name__ == "__main__":
    sys.exit(main())
