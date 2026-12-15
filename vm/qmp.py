#!/usr/bin/env python3
"""Drive the dev VM through QEMU's QMP socket: screenshots and input.

  qmp.py SOCK shot FILE.png
  qmp.py SOCK click X Y        (guest pixels)
  qmp.py SOCK move X Y
  qmp.py SOCK scroll X Y N     (N wheel notches, positive scrolls down)
  qmp.py SOCK type "text"
  qmp.py SOCK key NAME[+NAME]  (QEMU key names: ret, esc, tab, meta_l, ctrl-alt-f2 as ctrl+alt+f2)
"""
import json
import os
import socket
import sys
import time

# Guest display size; the tablet reports positions on a 0..32767 scale
WIDTH = int(os.environ.get("VM_WIDTH", "1280"))
HEIGHT = int(os.environ.get("VM_HEIGHT", "800"))

KEYS = {
    " ": "spc", "\n": "ret", "\t": "tab", "-": "minus", "=": "equal", ".": "dot", ",": "comma",
    "/": "slash", ";": "semicolon", "'": "apostrophe", "[": "bracket_left", "]": "bracket_right",
    "\\": "backslash", "`": "grave_accent",
}
SHIFTED = {
    "!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8", "(": "9", ")": "0",
    "_": "minus", "+": "equal", ":": "semicolon", '"': "apostrophe", "<": "comma", ">": "dot",
    "?": "slash", "{": "bracket_left", "}": "bracket_right", "|": "backslash", "~": "grave_accent",
}


class Qmp:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(path)
        self.file = self.sock.makefile("rw")
        self.file.readline()  # greeting
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        msg = {"execute": name}
        if args:
            msg["arguments"] = args
        self.file.write(json.dumps(msg) + "\n")
        self.file.flush()
        while True:
            reply = json.loads(self.file.readline())
            if "return" in reply:
                return reply["return"]
            if "error" in reply:
                raise RuntimeError(reply["error"].get("desc", str(reply)))

    def events(self, events):
        self.cmd("input-send-event", events=events)

    def move(self, x, y):
        self.events([
            {"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / WIDTH)}},
            {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / HEIGHT)}},
        ])

    def button(self, name, down):
        self.events([{"type": "btn", "data": {"button": name, "down": down}}])

    def key(self, names):
        keys = [{"type": "qcode", "data": n} for n in names]
        self.cmd("send-key", keys=keys)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    q = Qmp(sys.argv[1])
    op, args = sys.argv[2], sys.argv[3:]
    if op == "shot":
        q.cmd("screendump", filename=os.path.abspath(args[0]), format="png")
    elif op == "move":
        q.move(float(args[0]), float(args[1]))
    elif op == "click":
        q.move(float(args[0]), float(args[1]))
        time.sleep(0.15)
        q.button("left", True)
        time.sleep(0.08)
        q.button("left", False)
    elif op == "scroll":
        q.move(float(args[0]), float(args[1]))
        time.sleep(0.1)
        n = int(args[2])
        for _ in range(abs(n)):
            name = "wheel-down" if n > 0 else "wheel-up"
            q.button(name, True)
            q.button(name, False)
            time.sleep(0.03)
    elif op == "type":
        for ch in args[0]:
            if ch in SHIFTED:
                q.key(["shift", SHIFTED[ch]])
            elif ch.isupper():
                q.key(["shift", ch.lower()])
            else:
                q.key([KEYS.get(ch, ch)])
            time.sleep(0.04)
    elif op == "key":
        q.key(args[0].split("+"))
    else:
        print(__doc__)
        return 2
    time.sleep(0.1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
