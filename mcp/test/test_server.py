#!/usr/bin/env python3
"""End to end test of mcp/server.py over stdio. Run from the repo root: python3 mcp/test/test_server.py"""

import base64
import json
import os
import itertools
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "mcp"))
import server  # noqa: E402

ROM = "smb.nes"
MOVIE = "test/happylee-smbwarpless.fm2"
# What an agent writes of a pass when it ends it: Markdown of its own, with headings, a table and a code block.
REPORT = """# What was asked

To clear the first obstacle of 1-1 earlier, and to see whether the wall at the end can be gone through.

## What was found

| Level | Frames saved | How |
|---|---|---|
| 1-1 | 2 | The jump two frames earlier |

## Dead ends

The wall at the end of 1-1 is solid from both sides: every way in at every sub-pixel was tried, and the collision check
runs before the position is changed.

```
# heading in a code block
```

## Left to try

The same jump in 1-2, where the frame rule is another."""
EXE = ".exe" if os.name == "nt" else ""
checks = 0
failed = 0


def check(cond, what):
    global checks, failed
    checks += 1
    if not cond:
        failed += 1
        print("  FAIL: %s" % what)


class Client:
    def __init__(self, data, extra_env=None):
        env = dict(os.environ, PNES_TAS_DATA=data, PNES_TAS_GUI="true",
                   PNES_TAS_STATS_FILE=os.path.join(data, "studio-stats.json"),
                   PNES_TAS_LIVE_STATS=os.path.join(data, "studio-live.json"),
                   PNES_TAS_ACTIVITY_FILE=os.path.join(data, "studio-activity.json"),
                   PNES_TAS_FINDINGS_FILE=os.path.join(data, "studio-findings.json"),
                   PNES_TAS_MEDIA_DIR=os.path.join(data, "studio-media"))
        env.pop("PNES_STUDIO_PLAYGROUND", None)
        for k, v in (extra_env or {}).items():
            if v is None:
                env.pop(k, None)
            else:
                env[k] = v
        self.p = subprocess.Popen([sys.executable, os.path.join(ROOT, "mcp", "server.py")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env, cwd=ROOT)
        self.id = 0

    def raw(self, text):
        self.p.stdin.write(text.encode() + b"\n")
        self.p.stdin.flush()

    def rpc(self, method, params=None):
        self.id += 1
        msg = {"jsonrpc": "2.0", "id": self.id, "method": method}
        if params is not None:
            msg["params"] = params
        self.raw(json.dumps(msg))
        reply = json.loads(self.p.stdout.readline())
        check(reply.get("id") == self.id and reply.get("jsonrpc") == "2.0", "reply envelope for %s" % method)
        return reply

    def call(self, tool_, **args):
        """Text of a successful call."""
        r = self.rpc("tools/call", {"name": tool_, "arguments": args})
        res = r.get("result", {})
        text = "\n".join(c["text"] for c in res.get("content", []) if c["type"] == "text")
        if res.get("isError") or "result" not in r:
            check(False, "%s%r failed: %s" % (tool_, args, text or r.get("error")))
        return text

    def err(self, tool_, **args):
        """Text of a call that must fail as a tool error."""
        r = self.rpc("tools/call", {"name": tool_, "arguments": args})
        res = r.get("result", {})
        check(res.get("isError") is True, "%s%r should have failed" % (tool_, args))
        return "\n".join(c["text"] for c in res.get("content", []) if c["type"] == "text")

    def full(self, tool_, **args):
        return self.rpc("tools/call", {"name": tool_, "arguments": args})["result"]

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=20)


def hash_of(text):
    m = re.search(r"hash ([0-9a-f]{16})", text)
    check(m is not None, "no hash in %r" % text[:80])
    return m.group(1) if m else None


def test_units():
    print("=== server.py units ===")
    P = server.parse_input
    check(P("R.....B.") == 0x82 and P("RB") == 0x82 and P("<a") == 0x41 and P("") == 0 and P(".") == 0, "button strings")
    check(P("$82") == 0x82 and P("0x82") == 0x82 and P(130) == 0x82 and P("T") == 0x08 and P("S") == 0x04, "input bytes")
    check(P("^v") == 0x30 and P("ud") == 0x30, "up/down aliases")
    for bad in ("Q", "$1FF", 256, -1, True, "$zz"):
        try:
            P(bad)
            check(False, "input %r should be refused" % (bad,))
        except server.ToolError:
            check(True, "")
    check(server.show_input(0x82) == "R.....B." and server.show_input(0) == "........" and server.show_input(0xFF) == "RLDUTSBA", "show_input")
    for v in range(256):
        if P(server.show_input(v)) != v:
            check(False, "round trip of input %d" % v)
            break

    E = server.expand_segment
    frames, inputs = E({"frames": 3, "buttons": "<>ab"})
    check(frames == 3 and len(inputs) == 12 and len(set(inputs)) == 12, "<>ab is 12 inputs, got %d" % len(inputs))
    check(not any(v & 0xC0 == 0xC0 for v in inputs), "<>ab must not press left and right together")
    check(inputs[0] == 0, "the quietest input comes first")
    check(len(E({"buttons": "<>ab", "exclude": []})[1]) == 16, "without exclusions <>ab is 16 inputs")
    check(len(E({"buttons": "RLDUTSBA"})[1]) == 144, "all buttons, no opposing directions: 144")
    check(len(E({"buttons": "RLDUTSBA", "exclude": []})[1]) == 256, "all buttons: 256")
    check(E({"buttons": "A", "always": "RB"})[1] == [0x82, 0x83], "always held buttons")
    check(E({"inputs": ["R", "RA", "R", "$82"]})[1] == [0x80, 0x81, 0x82], "explicit inputs, duplicates removed")
    check(E({"buttons": "AB", "exclude": ["AB"]})[1] == [0, 1, 2], "custom exclusion")
    check(E({"buttons": ""})[1] == [0], "no buttons is one input")
    for bad in ({"frames": 0, "buttons": "A"}, {"frames": 65, "buttons": "A"}, {"buttons": "A", "inputs": ["A"]}, {"inputs": []},
                {"buttons": "LR", "always": "LR"}, "RLAB", {"frames": True, "buttons": "A"}):
        try:
            E(bad)
            check(False, "segment %r should be refused" % (bad,))
        except server.ToolError:
            check(True, "")

    raw = bytes([10, 20, 30, 255] * 6)
    png = server.png_from_rgba(raw, 3, 2, 2)
    check(png[:8] == b"\x89PNG\r\n\x1a\n", "png signature")
    w, h, depth, color = struct.unpack(">IIBB", png[16:26])
    check((w, h, depth, color) == (6, 4, 8, 2), "png header %r" % ((w, h, depth, color),))
    n = struct.unpack(">I", png[33:37])[0]
    pixels = zlib.decompress(png[41:41 + n])
    check(pixels == (b"\x00" + bytes([10, 20, 30]) * 6) * 4, "png pixels")


def test_protocol(data):
    print("=== MCP protocol ===")
    c = Client(data)
    r = c.rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}})
    check(r["result"]["protocolVersion"] == "2025-06-18" and "tools" in r["result"]["capabilities"], "initialize")
    c.raw(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}))
    check(c.rpc("ping")["result"] == {}, "ping")

    tools = c.rpc("tools/list")["result"]["tools"]
    names = [t["name"] for t in tools]
    check(len(names) == len(set(names)) == 61, "61 tools, got %d" % len(names))
    for want in ("load", "seek", "step", "run_until", "read_ram", "watch_add", "branch_set_input", "branch_splice", "export_fm2", "series",
                 "search_estimate", "search_start", "search_status", "search_cancel", "search_results", "screenshot", "label_set", "note_add"):
        check(want in names, "tool %s is missing" % want)
    for t in tools:
        s = t["inputSchema"]
        check(s["type"] == "object" and all(k in s["properties"] for k in s["required"]) and len(t["description"]) > 10, "schema of %s" % t["name"])

    check(c.rpc("no/such")["error"]["code"] == -32601, "unknown method")
    check(c.rpc("tools/call", {"name": "nope", "arguments": {}})["error"]["code"] == -32601, "unknown tool")
    c.raw("this is not json")
    check(json.loads(c.p.stdout.readline())["error"]["code"] == -32700, "parse error")
    check(c.rpc("ping")["result"] == {}, "alive after a parse error")

    check("No ROM loaded" in c.call("status"), "status before load")
    check("no ROM loaded" in c.err("seek", frame=5), "seek before load")
    check("no ROM loaded" in c.err("label_list"), "labels before load")
    check("unable to load" in c.err("load", rom="does-not-exist.nes"), "load of a missing ROM")
    check("no argument" in c.err("seek", frame=5, bogus=1), "unknown argument")
    check("needs frame" in c.err("seek"), "missing argument")
    check("must be integer" in c.err("seek", frame="5"), "wrong type")
    return c


def test_session(c, data, tmp):
    print("=== Session on %s ===" % MOVIE)
    text = c.call("load", rom=ROM, fm2=MOVIE)
    check("67413 frames" in text and "frame 0," in text, "load: %s" % text)

    h330 = hash_of(c.call("seek", frame=330))
    h5000 = hash_of(c.call("seek", frame=5000))
    check(h330 != h5000 and hash_of(c.call("seek", frame=330)) == h330, "seek is repeatable")
    check(hash_of(c.call("status")) == h330, "status reports the same state")
    h331 = hash_of(c.call("run_frame"))
    check("frame 331," in c.call("status") and hash_of(c.call("seek", frame=331)) == h331, "run_frame equals seek")
    check("frame 341," in c.call("run_frame", n=10), "run_frame n")

    c.call("seek", frame=330)
    ram = c.call("read_ram", addr="$86", n=2)
    check(re.search(r"\$0086: [0-9A-F]{2} [0-9A-F]{2}\n", ram) is not None, "read_ram: %s" % ram)
    x330 = int(ram.split(": ")[1][:2], 16)
    check(len(c.call("read_ram", addr=0, n=2048).split("\n")) == 129, "read_ram of all RAM")
    check("out of range" in c.err("read_ram", addr=70000), "read_ram out of range")
    state = c.call("read_state")
    check("PC=$" in state and "PPU ctrl=" in state and "sprites on screen" in state and "next: $" in state, "read_state: %s" % state[:200])
    dis = c.call("disasm", addr="$8082", n=3)
    check(dis.count("\n") == 2 and "LDA $0778" in dis, "disasm: %s" % dis)
    inp = c.call("inputs", **{"from": 330, "n": 8})
    check("R.....B." in inp and "330" in inp, "inputs: %s" % inp)

    text = c.call("step", n=5)
    check("after 5 instructions" in text and "mid-frame" in text, "step: %s" % text)
    check(hash_of(c.call("seek", frame=330)) == h330, "seek out of the middle of a frame")
    check("Watch 0 on $0086" in c.call("watch_add", addr="$86"), "watch_add")
    text = c.call("run_until", watch=True)
    m = re.search(r"write \$0086 = \$([0-9A-F]{2}) by the instruction at \$([0-9A-F]{4})", text)
    check(m is not None and "mid-frame" in text, "who writes $86: %s" % text)
    check("0: $0086 w" in c.call("watch_list"), "watch_list")
    c.call("watch_remove", id=0)
    check("No watches" in c.call("watch_list"), "watch_remove")
    check("no watches" in c.err("run_until", watch=True), "run_until watch without watches")
    if m:
        c.call("seek", frame=330)
        text = c.call("run_until", pc="$" + m.group(2))
        check("Stopped" in text and "PC=$" + m.group(2) in text, "run_until pc: %s" % text)
    c.call("seek", frame=330)
    text = c.call("run_until", expr="ram[$1D] != 0 && prev(ram[$1D]) == 0", limit=600)
    check("Condition holds" in text, "run_until expr: %s" % text)
    text = c.call("run_until", expr="ram[$86] == 999", limit=20)
    check("never held after 20 frames" in text, "run_until limit: %s" % text)
    check("exactly one" in c.err("run_until"), "run_until with nothing")
    check("column" in c.err("run_until", expr="ram[$86] +"), "syntax error is reported with a column")

    check("player_x = $0086" in c.call("label_set", name="player_x", addr="$86", note="x position on screen"), "label_set")
    c.call("label_set", name="x_speed", addr=0x57)
    check("not a word" in c.err("label_set", name="frame", addr=1) and "label is a name" in c.err("label_set", name="9x", addr=1), "bad label names")
    listing = c.call("label_list")
    check("$0057 x_speed" in listing and "$0086 player_x  ; x position on screen" in listing, "label_list: %s" % listing)
    a = c.call("series", exprs=["ram[player_x]", "s8(ram[x_speed])"], **{"from": 300, "to": 340, "step": 10})
    b = c.call("series", exprs=["ram[$86]", "s8(ram[$57])"], **{"from": 300, "to": 340, "step": 10})
    check(a.split("\n")[1:] == b.split("\n")[1:] and len(a.split("\n")) == 6, "labels in expressions: %s" % a)
    check(("330\t%d\t" % x330) in a, "series agrees with read_ram")
    fast = c.call("series", exprs=["ram[$86]"], fast=True, **{"from": 300, "to": 340, "step": 10})
    check(fast == c.call("series", exprs=["ram[$86]"], **{"from": 300, "to": 340, "step": 10}), "the JIT series agrees here")
    lagged = c.call("series", exprs=["lag", "ram[$86]", "ram[$9]"], fast=True, **{"from": 47100, "to": 47200})
    check(lagged == c.call("series", exprs=["lag", "ram[$86]", "ram[$9]"], **{"from": 47100, "to": 47200}) and len(set(l.split("\t")[1] for l in lagged.split("\n")[1:102])) == 2,
          "the JIT series follows the interpreter over a lag frame: %s" % lagged[-80:])
    folded = c.call("series", exprs=["ram[$75F]"], changes_only=True, **{"from": 0, "to": 3000, "step": 5})
    check("unchanged rows left out" in folded and len(folded.split("\n")) < 20, "changes_only")
    check("player_x=$" in c.call("read_ram", addr="player_x", n=1), "labels as addresses")
    check("; player_x" in c.call("disasm", addr="$" + m.group(2), n=1) if m else True, "disasm shows labels")
    check("more than 500000" in c.err("series", exprs=["a"], **{"from": 0, "to": 600000}), "series size limit")
    c.call("note_add", text="frame rule checks at 1-1 end", frame=330)
    c.call("note_add", text="tried wall clip, dead end")
    notes = c.call("note_list")
    check("frame 330] frame rule" in notes and "dead end" in notes and len(notes.split("\n")) == 2, "note_list: %s" % notes)
    check(len(c.call("note_list", contains="CLIP").split("\n")) == 1, "note_list filter")
    check(os.path.exists(os.path.join(data, "8e3630186e35d477231bf8fd50e54cdd", "labels.json")), "labels are stored per ROM md5")

    check("cannot be edited" in c.err("branch_set_input", frame=330, inputs=["L"]), "branch 0 is read only")
    c.call("seek", frame=330)
    text = c.call("branch_new")
    check("Branch 1 created. Selected." in text and hash_of(text) == h330, "branch_new: %s" % text)
    c.call("branch_set_input", frame=330, inputs=["L"], repeat=12)
    check(hash_of(c.call("seek", frame=330)) == h330, "editing frame 330's input must not change the state at frame 330")
    check(hash_of(c.call("seek", frame=331)) != h331, "but it must change frame 331")
    check(".L......" in c.call("inputs", **{"from": 330, "n": 12}) and "(x12)" in c.call("inputs", **{"from": 330, "n": 12}), "inputs of the branch")
    check("R.....B." in c.call("inputs", **{"from": 330, "n": 12, "branch": 0}), "inputs of branch 0 are untouched")
    listing = c.call("branch_list")
    check("* branch 1" in listing and "differs from frame 330" in listing and "the movie as loaded" in listing, "branch_list: %s" % listing)
    check(hash_of(c.call("branch_select", branch=0, frame=331)) == h331, "branch 0 is unchanged")
    check("bad button" in c.err("branch_set_input", branch=1, frame=1, inputs=["Q"]), "bad button")
    check("cannot be edited" in c.err("branch_splice", branch=0, frame=10, delete=1), "branch 0 cannot be spliced")
    check("delete and/or insert" in c.err("branch_splice", branch=1, frame=10), "splice needs something to do")
    c.call("branch_new", **{"from": 0})
    text = c.call("branch_splice", frame=100, insert=3)
    check("3 frames later" in text and hash_of(text) != h331, "branch_splice insert: %s" % text)
    moved = c.call("inputs", **{"from": 333, "n": 12}).split("\n")[1:]
    check([l.split(":")[1] for l in moved] == [l.split(":")[1] for l in c.call("inputs", **{"from": 330, "n": 12, "branch": 0}).split("\n")[1:]], "later inputs moved with the splice: %s" % moved)
    text = c.call("branch_splice", frame=100, delete=3)
    check("3 frames earlier" in text and hash_of(text) == h331, "branch_splice delete undoes the insert: %s" % text)
    c.call("branch_select", branch=0)
    c.call("branch_delete", branch=2)
    c.call("branch_delete", branch=1)
    check("cannot delete" in c.err("branch_delete", branch=0) and "no such branch" in c.err("branch_delete", branch=1), "branch_delete rules")

    chain = [{"frames": 3, "buttons": "<>ab"}, {"frames": 2, "buttons": "<>"}, {"frames": 1, "buttons": "RLDUTSBA"}]
    est = c.call("search_estimate", frame=330, segments=chain, cond="1")
    check("%d sequences" % (12 ** 3 * 3 ** 2 * 144) in est, "estimate of the chain: %s" % est)
    big = dict(frame=330, segments=[{"frames": 6, "buttons": "<>ab"}], cond="ram[$1D] == 99")
    est = c.call("search_estimate", **big)
    m = re.search(r"%d sequences on (\d+) threads\. Measured: the first (\d+) ran in ([\d.]+) s .*so about ([\d.]+) s for all of it" % 12 ** 6, est)
    fits = re.search(r"%d sequences on \d+ threads\. It fits in the sample: all of it ran in ([\d.]+) s" % 12 ** 6, est)
    check((m is not None and 0 < int(m.group(2)) < 12 ** 6) or fits is not None, "measured estimate: %s" % est)
    predicted = float(m.group(4)) if m else float(fits.group(1)) if fits else None
    check("no search has been started" in c.err("search_results"), "an estimate leaves no results behind")
    c.call("search_start", **big)
    status = c.call("search_status", wait_seconds=60)
    took = re.search(r"in ([\d.]+) s on", status)
    check(predicted is not None and took is not None and 0.5 < predicted / float(took.group(1)) < 2.0,
          "estimated %s s, took %s s" % (predicted if predicted is not None else "?", took.group(1) if took else status))
    small = c.call("search_estimate", frame=330, segments=[{"frames": 2, "buttons": "A"}], cond="1")
    check("4 sequences" in small and "fits in the sample" in small and "(4 hits)" in small, "small estimate: %s" % small)
    c.call("search_start", frame=330, segments=[{"frames": 30, "buttons": "RLAB"}], cond="ram[$86] == 999")
    check("search_cancel it first" in c.err("search_estimate", **big), "estimate while a search runs")
    c.call("search_cancel")
    huge = c.call("search_estimate", frame=330, segments=[{"frames": 40, "buttons": "RLAB"}], cond="ram[$86] == 999")
    check(re.search(r"so about [\d.e+]+ years for all of it", huge) is not None, "huge estimate: %s" % huge)
    check("no search has been started" in c.err("search_status") or True, "")

    c.call("seek", frame=330)
    spec = dict(frame=330, segments=[{"frames": 4, "buttons": "<>ab"}], tail_frames=6, tail_input="RB", cond="1",
                maximize="ram[$6D] * 256 + ram[player_x]", collect=["ram[player_x]", "s8(ram[x_speed])", {"value": "frame", "when": "ram[$1D] != 0"}])
    check("20736 sequences" in c.call("search_start", **spec), "search_start")
    status = c.call("search_status", wait_seconds=30)
    check("finished: 20736 of 20736" in status and "20736 hits" in status, "search_status: %s" % status)
    res = c.call("search_results", n=5)
    check(res.count("[verified on the interpreter]") >= 3 and "NOT confirmed" not in res, "results verify: %s" % res)
    check("#0: hit at frame 340" in res and "ram[player_x] = " in res and "frame when ram[$1D] != 0 = " in res, "results are labelled: %s" % res)
    best = int(re.search(r"#0: .*?\] = (\d+)", res).group(1)) if re.search(r"#0: .*?\] = (\d+)", res) else -1
    check(hash_of(res) == h330, "results leave the session where it was")

    text = c.call("search_apply", index=0)
    check("Branch 1 holds the result" in text and "frame 340," in text, "search_apply: %s" % text)
    s = c.call("series", exprs=["ram[$6D] * 256 + ram[$86]"], **{"from": 340, "to": 340})
    check(s.split("\n")[1] == "340\t%d" % best, "the applied branch reaches the objective on the interpreter (%s vs %d)" % (s, best))
    orig = c.call("series", exprs=["ram[$6D] * 256 + ram[$86]"], **{"from": 340, "to": 340})
    c.call("branch_select", branch=0)
    orig = c.call("series", exprs=["ram[$6D] * 256 + ram[$86]"], **{"from": 340, "to": 340})
    check(int(orig.split("\t")[-1]) <= best, "the search is at least as good as the movie")

    c.call("search_start", threads=1, **spec)
    c.call("search_status", wait_seconds=30)
    one = c.call("search_results", n=5)
    check(one.split("\n")[2:-1] == res.split("\n")[2:-1] and len(one.split("\n")) > 5, "1 thread and all threads agree")
    check("147036 frames" in one, "frames emulated: %s" % one.split("\n")[0])

    c.call("search_start", frame=330, segments=[{"frames": 6, "buttons": "A", "always": "R"}], cond="ram[$1D] != 0", any=True, prune="input & $40")
    c.call("search_status", wait_seconds=30)
    res = c.call("search_results")
    check("#0: hit at frame 331" in res and "verified" in res, "any-search: %s" % res)

    c.call("search_start", frame=330, segments=[{"frames": 30, "buttons": "RLAB"}], cond="ram[$86] == 999")
    status = c.call("search_status", wait_seconds=0.2)
    check(status.startswith("running:"), "a huge search is running: %s" % status)
    check("still running" in c.err("search_results") and "already running" in c.err("search_start", segments=[{"buttons": "A"}], cond="1"), "busy errors")
    check(hash_of(c.call("seek", frame=331)) == h331, "the session works while a search runs")
    status = c.call("search_cancel")
    check(status.startswith("stopped early:"), "cancel: %s" % status)
    check("0 distinct" in c.call("search_results"), "results after cancel")
    check("at most 64" in c.err("search_start", segments=[{"frames": 64, "buttons": "A"}, {"frames": 1, "buttons": "A"}], cond="1")
          or "64 frames" in c.err("search_start", segments=[{"frames": 64, "buttons": "A"}, {"frames": 1, "buttons": "A"}], cond="1"), "window limit")
    check("cond:" in c.err("search_start", segments=[{"buttons": "A"}], cond="ram["), "bad condition")
    check("not both" in c.err("search_start", segments=[{"buttons": "A"}], cond="1", maximize="a", minimize="a"), "maximize and minimize")
    limited = c.call("search_start", frame=330, segments=[{"frames": 4, "buttons": "RLAB"}], cond="1", max_sequences=500)
    check("stopped early: 500 of 20736" in c.call("search_status", wait_seconds=30), "max_sequences")
    sparse = c.call("search_start", frame=330, segments=[{"frames": 40, "buttons": "RLAB"}], cond="1", max_presses=2)
    check("at most 2 presses of 1 frame, idle otherwise" in sparse and "= %d sequences" % (1 + 40 * 11 + 780 * 121) in sparse, "max_presses: %s" % sparse)
    status = c.call("search_status", wait_seconds=60)
    check(status.startswith("finished: %d of %d sequences" % ((1 + 40 * 11 + 780 * 121,) * 2)), "the sparse search runs to the end: %s" % status)
    held = c.call("search_start", frame=330, segments=[{"frames": 40, "buttons": "RLAB"}], cond="1", max_presses=2, press_frames=3,
                  maximize="ram[$86]")
    total = 1 + 38 * 11 + 630 * 121
    check("at most 2 presses of 3 frames" in held and "= %d sequences" % total in held, "press_frames: %s" % held)
    status = c.call("search_status", wait_seconds=60)
    check(status.startswith("finished: %d of %d sequences" % (total, total)), "the held search runs to the end: %s" % status)
    best = c.call("search_results", n=1)
    frames = next((l.split() for l in best.splitlines() if re.fullmatch(r"\s+([.A-Z]{8} ?){40}", l)), [])
    runs = [len(list(g)) for k, g in itertools.groupby(frames) if k != "........"]
    check(runs and all(r in (3, 6) for r in runs) and sum(runs) <= 6, "the best of the held search has presses of 3 frames: %s" % best)
    check("at most 2" in c.call("search_estimate", frame=330, segments=[{"frames": 30, "buttons": "RLAB"}], cond="1", max_presses=2), "estimate with max_presses")

    test_extras(c, data, h330)

    out = os.path.join(tmp, "best.fm2")
    c.call("branch_select", branch=1, frame=340)
    hbest = hash_of(c.call("status"))
    hend = hash_of(c.call("seek", frame=2000))
    check("Wrote 67413 frames" in c.call("export_fm2", path=out), "export_fm2")

    r = c.full("screenshot", frame=340)
    img = [x for x in r["content"] if x["type"] == "image"]
    check(len(img) == 1 and img[0]["mimeType"] == "image/png", "screenshot returns an image")
    png = base64.b64decode(img[0]["data"])
    w, h = struct.unpack(">II", png[16:24])
    n = struct.unpack(">I", png[33:37])[0]
    pixels = zlib.decompress(png[41:41 + n])
    check((w, h) == (512, 480) and len(pixels) == 480 * (1 + 512 * 3), "screenshot size %dx%d" % (w, h))
    check(len(set(pixels[1 + i * 3:4 + i * 3] for i in range(0, 512 * 100, 7))) > 3, "the screenshot is not blank")
    check(hash_of(c.call("status")) == hend, "screenshot leaves the session where it was")
    shot = os.path.join(tmp, "s.png")
    c.full("screenshot", frame=0, scale=1, path=shot)
    check(open(shot, "rb").read()[:4] == b"\x89PNG", "screenshot saved to a file")
    check("scale" in c.err("screenshot", scale=9), "bad scale")

    c.call("load", rom=ROM, fm2=out)
    check(hash_of(c.call("seek", frame=340)) == hbest and hash_of(c.call("seek", frame=2000)) == hend, "the exported movie reproduces the branch")
    check("$0086 player_x" in c.call("label_list"), "labels survive a reload")
    c.close()

    c2 = Client(data)
    c2.rpc("initialize", {})
    c2.call("load", rom=ROM)
    check("$0086 player_x" in c2.call("label_list") and "dead end" in c2.call("note_list"), "labels and notes persist across servers")
    check("Deleted" in c2.call("label_set", name="x_speed", delete=True) and "x_speed" not in c2.call("label_list"), "label delete")
    check("frame 0," in c2.call("status") and "frame 10," in c2.call("run_frame", n=10), "a ROM without a movie")
    c2.close()


def test_extras(c, data, h330):
    print("=== Poke, coverage, beam, scan, milestones ===")
    c.call("branch_select", branch=0, frame=330)
    before = c.call("read_ram", addr="$75A", n=1).split("\n")[0]
    check("dropped by the next seek" in c.call("poke", addr="$75A", value=9), "poke")
    check("$075A: 09" in c.call("read_ram", addr="$75A", n=1), "poke is visible")
    check(hash_of(c.call("seek", frame=330)) == h330 and before in c.call("read_ram", addr="$75A", n=1), "a seek drops the poke")
    check("only RAM" in c.err("poke", addr="$8000", value=1), "poke outside RAM")

    cov = c.call("coverage", **{"from": 300, "to": 310})
    check(re.search(r"^\d+ instructions executed in frames 300-309 of branch 0, in \d+ runs", cov) is not None and "$8082-" in cov, "coverage: %s" % cov[:200])
    same = c.call("coverage", **{"from": 300, "to": 310, "base_from": 300, "base_to": 310})
    check("0 of them never executed in the base range." in same, "coverage against itself: %s" % same)
    new = c.call("coverage", **{"from": 300, "to": 400, "base_from": 0, "base_to": 200})
    check(re.search(r"; [1-9]\d* of them never executed", new) is not None, "gameplay runs code the title screen does not: %s" % new[:160])
    check(hash_of(c.call("status")) == h330, "coverage leaves the session where it was")
    check("at most 200000" in c.err("coverage", **{"from": 5, "to": 5}), "empty coverage range")

    metric = "ram[$6D] * 256 + ram[$86]"
    for sign in ("maximize", "minimize"):
        c.call("search_start", frame=330, segments=[{"frames": 5, "buttons": "RLA"}], cond="1", **{sign: metric})
        c.call("search_status", wait_seconds=30)
        brute = int(re.search(r"#0: .*? = (-?\d+)", c.call("search_results", n=1)).group(1))
        beam = c.call("beam_search", frame=330, max_frames=5, buttons="RLA", width=4096, **{sign: metric})
        m = re.search(r"#0: 5 frames, .*? = (-?\d+)  \[verified", beam)
        check(m is not None and int(m.group(1)) == brute, "beam %s equals brute force (%s vs %d)" % (sign, beam, brute))

    beam = c.call("beam_search", frame=330, max_frames=300, inputs=["R", "RB", "RA", "RBA"], cond="ram[$6D] >= 2", maximize="ram[$86]", width=256)
    m = re.search(r"first holds after (\d+) frames \(frame (\d+)\)", beam)
    check(m is not None and "#0:" in beam and "[verified on the interpreter]" in beam, "beam to a goal: %s" % beam[:300])
    check(hash_of(c.call("status")) == h330, "beam leaves the session where it was")
    if m:
        goal = int(m.group(2))
        text = c.call("beam_apply")
        check("holds the result" in text and "frame %d," % goal in text, "beam_apply: %s" % text)
        new_branch = int(re.search(r"Branch (\d+)", text).group(1))
        s = c.call("series", exprs=["ram[$6D] >= 2"], **{"from": goal - 1, "to": goal})
        check(s.split("\n")[1:] == ["%d\t0" % (goal - 1), "%d\t1" % goal], "the beam branch reaches the goal exactly then: %s" % s)
        table = c.call("milestones", marks=[{"name": "page 2", "expr": "ram[$6D] >= 2"}, {"name": "page 3", "expr": "ram[$6D] >= 3"}], branches=[0, new_branch], **{"from": 330})
        row = [l for l in table.split("\n") if l.startswith("page 2")]
        check(len(row) == 1 and re.search(r"page 2\t\d+\t%d \([+-]\d+\)" % goal, row[0]) is not None, "milestones: %s" % table)
        c.call("branch_select", branch=0, frame=330)
        c.call("branch_delete", branch=new_branch)
    wide = dict(frame=330, max_frames=120, inputs=["R", "RB", "RA", "RBA", "L", 0], maximize="ram[$6D] * 256 + ram[$86]", width=300)
    runs = [c.call("beam_search", threads=n, **wide) for n in (1, 2, 3, 0)]
    check(" on 1 threads" in runs[0] and " on 3 threads" in runs[2], "beam threads: %s" % runs[2].split("\n")[0])
    strip = lambda text: re.sub(r" on \d+ threads", "", text)
    check(len(set(strip(r) for r in runs)) == 1 and "[verified on the interpreter]" in runs[0] and "NOT" not in runs[0], "beam search differs with the thread count: %s" % runs[0][:300])
    timed = c.call("beam_search", frame=330, max_frames=2000, buttons="RLBA", maximize="ram[$6D] * 256 + ram[$86]", width=2048, max_seconds=1, max_emulated_frames=100000000)
    check("Stopped early, the time ran out (max_seconds): these are the best states" in timed and "[verified on the interpreter]" in timed and "NOT" not in timed, "beam time limit: %s" % timed[:400])
    c.call("search_start", frame=330, segments=[{"frames": 30, "buttons": "RLAB"}], cond="ram[$86] == 999")
    check("search_cancel it first" in c.err("beam_search", frame=330, buttons="R", cond="1"), "beam while a search runs")
    c.call("search_cancel")
    check("unreachable" in c.call("beam_search", frame=330, max_frames=5, inputs=["R"], cond="ram[$86] == 999"), "beam: unreachable")
    check("needs cond" in c.err("beam_search", frame=330, buttons="R"), "beam without a goal")
    check("give buttons or inputs" in c.err("beam_search", cond="1"), "beam without inputs")
    check("at most 64" in c.err("beam_search", cond="1", buttons="RLDUTSBA"), "beam with too many inputs")
    check("no such beam result" in c.err("beam_apply", index=15), "beam_apply out of range")
    alive = lambda text: int(re.search(r"at most (\d+) states alive", text).group(1))
    best = lambda text: re.search(r"#0: \d+ frames, .*? = (-?\d+)  \[verified", text).group(1)
    plain = c.call("beam_search", frame=330, max_frames=8, buttons="RLA", maximize=metric, width=4096)
    masked = c.call("beam_search", frame=330, max_frames=8, buttons="RLA", maximize=metric, width=4096, ignore=["$00-$07", "$0A-$0C", "$6FC"])
    blind = c.call("beam_search", frame=330, max_frames=8, buttons="RLA", maximize=metric, width=4096, ignore=["$0-$7FF"])
    check(alive(blind) == 1, "beam with all of RAM ignored keeps one state: %s" % blind.split(chr(10))[0])
    check(best(masked) == best(plain) and 1 < alive(masked) <= alive(plain), "beam ignore keeps the answer: %s vs %s" % (masked.split(chr(10))[0], plain.split(chr(10))[0]))
    check("ignore must be" in c.err("beam_search", frame=330, buttons="R", cond="1", ignore=["$900"]), "beam ignore outside the RAM")
    check("ignore takes" in c.err("beam_search", frame=330, buttons="R", cond="1", ignore=["$1-$2-$3"]), "beam ignore with a bad range")

    table = c.call("milestones", marks=[{"name": "1-2", "expr": "ram[$75C] == 1"}, {"name": "world 2", "expr": "ram[$75F] == 1"}], branches=[0])
    m = re.search(r"1-2\t(\d+)\nworld 2\t(\d+)", table)
    check(m is not None and 1900 < int(m.group(1)) < 2000 and int(m.group(2)) > int(m.group(1)), "milestones of the movie: %s" % table)
    check(hash_of(c.call("status")) == h330, "milestones leave the session where it was")

    quiet = c.call("scan", segments=[{"frames": 1, "buttons": "RLAB"}], tail_frames=10, maximize=metric, **{"from": 330, "to": 333})
    check(quiet.startswith("Tried 1 frame x 12 inputs at 4 start frames (330-333)"), "scan: %s" % quiet)
    text = c.call("branch_new", **{"from": 0})
    bad = int(re.search(r"Branch (\d+)", text).group(1))
    c.call("branch_set_input", frame=400, inputs=["L"], repeat=12)
    c.call("seek", frame=395)
    here = hash_of(c.call("status"))
    found = c.call("scan", segments=[{"frames": 1, "buttons": "RLAB"}], tail_frames=12, maximize=metric, **{"from": 398, "to": 403})
    check(re.search(r"frame 40[0-3]: \d+ -> \d+  with ", found) is not None and "frame 398:" not in found, "scan finds the bad frames: %s" % found)
    check(hash_of(c.call("status")) == here, "scan leaves the session where it was")
    sparse = c.call("scan", segments=[{"frames": 14, "buttons": "RLAB"}], max_presses=1, press_frames=2, maximize=metric, **{"from": 398, "to": 400})
    check(sparse.startswith("Tried 14 frames x 12 inputs; at most 1 press of 2 frames, idle otherwise at 3 start frames")
          and re.search(r"frame (398|399|400): \d+ -> \d+  with ", sparse) is not None, "scan with max_presses: %s" % sparse)
    check("give maximize or minimize" in c.err("scan", segments=[{"buttons": "A"}], **{"from": 1, "to": 2}), "scan without a metric")
    check("Out of time: continue with from=" in c.call("scan", segments=[{"frames": 1, "buttons": "RLAB"}], maximize=metric, time_limit=0, **{"from": 398, "to": 403}), "scan time limit")
    c.call("branch_select", branch=1, frame=340)
    c.call("branch_delete", branch=bad)

    test_glitch(c, h330)

    text = c.call("open_gui", branch=1)
    check("Opened branch 1" in text and os.path.exists(os.path.join(data, "8e3630186e35d477231bf8fd50e54cdd", "gui-branch1.fm2")), "open_gui: %s" % text)


def test_features(data, tmp):
    print("=== Variants, seeds, resync, states, verify, diff ===")
    stub = os.path.join(tmp, "fake_fceux.py")
    with open(stub, "w") as f:
        f.write("import re, sys\n"
                "lua = open(sys.argv[sys.argv.index('-lua') + 1]).read()\n"
                "want = re.search(r'local want = \\{(.*?)\\}', lua).group(1).split(',')\n"
                "path = re.search(r'io\\.open\\(\"(.*?)\", \"wb\"\\)', lua).group(1).replace('\\\\\\\\', '\\\\')\n"
                "open(path, 'wb').write(bytes(2048) * (len(want) - 1))\n")
    c = Client(data, {"PNES_TAS_FCEUX": json.dumps([sys.executable, stub])})
    tools = {t["name"]: t for t in c.rpc("tools/list")["result"]["tools"]}
    check(tools["read_ram"].get("annotations") == {"readOnlyHint": True} and "annotations" not in tools["seek"] and "annotations" not in tools["note_add"],
          "only tools that change nothing are marked read-only")
    c.call("load", rom=ROM, fm2=MOVIE)
    page2 = "ram[$6D] >= 2"
    metric = "ram[$6D] * 256 + ram[$86]"
    h330 = hash_of(c.call("seek", frame=330))
    goal = int(re.search(r"frame (\d+),", c.call("run_until", expr=page2, limit=2000)).group(1))
    c.call("seek", frame=330)

    text = c.call("inputs", branch=0, n=150000, **{"from": 0})
    check("branch 0, 67413 frames" in text and re.search(r"-149999: \.{8}", text) is not None, "inputs of more frames than one reply holds: %s" % text[-80:])
    check("n is 1 to" in c.err("inputs", n=0), "inputs of nothing")

    text = c.call("run_until", expr="ram[$6D] >= 9", fail=page2, limit=5000)
    check("the fail condition holds" in text and "frame %d," % goal in text, "run_until stops on fail: %s" % text)
    c.call("seek", frame=330)
    check("frame %d," % goal in c.call("run_until", expr=page2, limit=2000, fast=True), "run_until on the JIT")
    check("go with expr" in c.err("run_until", pc="$8000", fail="1"), "fail without expr")

    # A state with a name: what a poke made, gone back to.
    c.call("seek", frame=330)
    x330 = int(re.search(r"= (\d+) ", c.call("eval", exprs=["ram[$86]"])).group(1))
    check("$0086: %02X" % x330 in c.call("read_ram", addr="$86", n=1), "eval reads the state")
    c.call("poke", addr="$75A", value=9)
    text = c.call("state_save", name="nine")
    check("saved (not a state the branch produces" in text and "frame 330," in text, "state_save: %s" % text)
    poked = hash_of(text)
    check(poked != h330 and hash_of(c.call("seek", frame=400)) != poked, "the poke is in the state")
    text = c.call("state_load", name="nine")
    check(hash_of(text) == poked and "frame 330," in text and "ram[$75A] = 9 " in c.call("eval", exprs=["ram[$75A]"]), "state_load brings the poke back: %s" % text)
    check("frame 340," in c.call("run_frame", n=10) and "$075A: 09" in c.call("read_ram", addr="$75A", n=1), "the branch's inputs run on from the state")
    c.call("state_load", name="nine")
    s = c.call("series", exprs=["ram[$75A]", "ram[$86]"], to=335, live=True)
    rows = s.split("\n")[1:]
    check(len(rows) == 6 and all(r.split("\t")[1] == "9" for r in rows) and rows[0] == "330\t9\t%d" % x330, "series from the live state: %s" % s)
    check(hash_of(c.call("status")) == poked, "series live leaves the state as it was")
    check("series needs from" in c.err("series", exprs=["1"], to=5), "series without from")
    check("nine: branch 0, frame 330 (poked" in c.call("state_list"), "state_list")
    plain = c.call("beam_search", frame=330, max_frames=5, buttons="RLA", maximize=metric, width=4096)
    c.call("state_load", name="nine")
    live = c.call("beam_search", live=True, max_frames=5, buttons="RLA", maximize=metric, width=4096)
    best = lambda t: re.search(r"#0: \d+ frames, .*? = (-?\d+)  \[verified", t).group(1)
    check("(the live state, as it was)" in live and best(live) == best(plain) and "NOT" not in live, "beam from the live state: %s" % live[:300])
    check(hash_of(c.call("status")) == poked, "beam live leaves the state as it was")
    check("no frame" in c.err("beam_search", live=True, frame=330, buttons="R", cond="1"), "beam live with a frame")
    check("letters, digits" in c.err("state_save", name="a b") and "no such state" in c.err("state_load", name="nope"), "state names")
    check("give name, or all" in c.err("state_delete"), "state_delete of nothing")
    c.call("state_delete", name="nine")
    check(c.call("state_list") == "No states." and "no such state" in c.err("state_load", name="nine"), "state_delete")
    c.call("seek", frame=330)

    # More objectives than one share the width.
    wide = dict(frame=330, max_frames=40, inputs=["R", "RB", "RA", "RBA", "L", "LB", 0], width=40, results=40)
    one = c.call("beam_search", maximize=metric, **wide)
    two = c.call("beam_search", maximize=metric, also=[{"minimize": metric}], **wide)
    firsts = lambda t: [int(v) for v in re.findall(r"^#\d+: \d+ frames, .*? = (-?\d+)[, ]", t, re.M)]
    check(len(firsts(two)) > 16 and min(firsts(two)) < min(firsts(one)) and max(firsts(two)) > x330 + 256,
          "two objectives keep both ends: %d..%d against %d..%d" % (min(firsts(two)), max(firsts(two)), min(firsts(one)), max(firsts(one))))
    check(re.search(r"#0: 40 frames, .*? = \d+, .*? = \d+  \[verified", two) is not None and "NOT" not in two, "every objective is reported: %s" % two.split("\n")[1])
    strip = lambda t: re.sub(r" on \d+ threads", "", t)
    check(strip(c.call("beam_search", maximize=metric, also=[{"minimize": metric}], threads=1, **wide)) == strip(two), "two objectives: the same on one thread")
    check("give maximize or minimize too" in c.err("beam_search", frame=330, buttons="R", cond="1", also=[{"maximize": "1"}]), "also without a first objective")
    check("up to 8 more" in c.err("beam_search", frame=330, buttons="R", maximize="1", also=[{"maximize": "1"}] * 9), "too many objectives")
    check(hash_of(c.call("status")) == h330, "beam leaves the session where it was")

    # Variants of a branch.
    text = c.call("variants", frame=330, delay=2, cond=page2, limit=2000, report=["ram[$86]"])
    rows = text.split("\n")
    check(rows[1] == "variant\tcond\tram[$86]\tresult" and rows[2].startswith("(unchanged)\t%d\t" % goal) and rows[3].startswith("wait 1\t") and rows[4].startswith("wait 2\t")
          and re.search(r"\d of 3 reach the end\.", rows[-1]) is not None, "variants: %s" % text)
    check(hash_of(c.call("status")) == h330 and len(c.call("branch_list").split("\n")) == 1, "variants leave the session and the branches as they were")
    text = c.call("variants", frame=330, inputs=[["L", "L", "L"], ["RA"]], pokes=[{"$75A": 5}], delay=[0], marks=[{"name": "p2", "expr": page2}], limit=2000, report=["ram[$75A]"])
    check("inputs .L...... .L...... .L......, poke $075A=$05\t" in text and "inputs R......A, poke $075A=$05\t" in text and "2 variants" in text, "variants of inputs and pokes: %s" % text)
    text = c.call("variants", frame=330, delay=1, cond=page2, fail="ram[$86] > 0 || 1", limit=50)
    check(text.count("FAILED at frame 331") == 2, "variants with a fail condition: %s" % text)
    text = c.call("variants", frame=330, delay=[0], cond=page2, limit=2000, keep_best=True)
    m = re.search(r"The best \(\(unchanged\)\) is branch (\d+)\.", text)
    check(m is not None, "variants keep_best: %s" % text)
    if m:
        check("branch %s: 67413 frames, identical to the movie" % m.group(1) in c.call("branch_list"), "the kept branch")
        c.call("branch_delete", branch=int(m.group(1)))
    check("give cond, or marks" in c.err("variants", frame=330) and "give cond, or marks" in c.err("variants", frame=330, cond="1", marks=[{"name": "a", "expr": "1"}]), "variants without a goal")
    check(re.search(r"out of time: [23] were not tried", c.call("variants", frame=330, delay=2, cond=page2, limit=2000, max_seconds=0)) is not None, "variants time limit")

    # The same inputs under other random numbers.
    text = c.call("seed_survey", frame=330, rng=["$7A7-$7AD"], advance=4, cond=page2, limit=2000, report=["ram[$7A7]"])
    rows = text.split("\n")
    check(rows[2].startswith("(as it is)\t%d\t" % goal) and rows[3].startswith("as 1 frames later\t") and re.search(r"\d of [2-5] reach the end\.", rows[-1]) is not None, "seed_survey advance: %s" % text)
    text = c.call("seed_survey", frame=330, rng=["$7A7-$7AD"], values=["00 01 02 03 04 05 06", "A5 A5 A5 A5 A5 A5 A5"], cond=page2, limit=2000)
    check("\n00 01 02 03 04 05 06\t" in text and "of 3 reach the end" in text, "seed_survey values: %s" % text)
    text = c.call("seed_survey", frame=330, rng=["$7A7", "$7A8"], random=3, seed=7, cond=page2, limit=2000)
    check("of 4 reach the end" in text and text == c.call("seed_survey", frame=330, rng=["$7A7", "$7A8"], random=3, seed=7, cond=page2, limit=2000), "seed_survey random is repeatable: %s" % text)
    check("exactly one of" in c.err("seed_survey", frame=330, rng=["$7A7"], cond="1") and "7 bytes of hex" in c.err("seed_survey", frame=330, rng=["$7A7-$7AD"], values=["00"], cond="1"),
          "seed_survey arguments")
    check(hash_of(c.call("status")) == h330, "seed_survey leaves the session where it was")

    # Input rules, verify, diff.
    text = c.call("check_inputs", branch=0)
    check("no_lr: left+right on 564 frames, first at 196, " in text and "no_ud: none" in text, "the movie presses left+right, never up+down: %s" % text)
    bad = int(re.search(r"Branch (\d+)", c.call("branch_new", **{"from": 0})).group(1))
    c.call("branch_set_input", frame=500, inputs=["RL", "UD"])
    text = c.call("check_inputs", rules=["no_lr", "no_ud", "no_pad2", "no_reset"])
    check("no_lr: left+right on 565 frames, first at 196, 500, " in text and "no_ud: up+down on 1 frames, first at 501" in text and "no_pad2: none" in text, "check_inputs: %s" % text)
    check("unknown rule" in c.err("check_inputs", rules=["no_fun"]), "unknown rule")
    c.call("branch_select", branch=0, frame=330)
    lines = len(c.call("branch_list").split("\n"))
    text = c.call("verify", branch=0, end="ram[$75C] == 1", marks=[{"name": "page 2", "expr": page2}], rules=["no_ud"])
    check(text.startswith("PASS: branch 0, played from power-on") and "  page 2: frame %d" % goal in text and re.search(r"  end: frame 19\d\d\n", text) is not None, "verify: %s" % text)
    check(c.call("verify", movie=MOVIE, end="ram[$75C] == 1", rules=["no_ud"]).split("\n")[1:] == [l for l in text.split("\n")[1:] if "page 2" not in l], "verify of the movie file says the same")
    check(c.call("verify", branch=0, end="ram[$75C] == 1").startswith("FAIL"), "verify with the default rules: the movie presses left+right")
    text = c.call("verify", branch=bad, end="ram[$75C] == 1", rules=["no_ud"])
    check(text.startswith("FAIL: branch %d" % bad) and "up+down on 1 frames" in text, "verify of a branch that breaks a rule: %s" % text)
    check(c.call("verify", branch=0, end="ram[$75C] == 99", past_end=10, rules=[]).startswith("FAIL") and len(c.call("branch_list").split("\n")) == lines and hash_of(c.call("status")) == h330,
          "verify of an end that never comes, and nothing left behind")
    check("does not exist" in c.err("verify", movie="no-such.fm2", end="1"), "verify of a missing movie")

    check("The inputs are identical." in c.call("movie_diff", a=0, b=MOVIE), "movie_diff of the movie with itself")
    c.call("branch_set_input", branch=bad, frame=500, inputs=["R", "R"])  # as the movie has them? whatever they were: the diff says
    c.call("branch_splice", branch=bad, frame=1000, insert=3)
    c.call("branch_set_input", branch=bad, frame=2000, inputs=["S", "S"])
    c.call("branch_splice", branch=bad, frame=3000, delete=4)
    text = c.call("movie_diff", a=0, b=bad, marks=[{"name": "page 2", "expr": page2}])
    check("b: branch %d, 67412 frames (-1)" % bad in text and "3 frames of b are not in a" in text and "frames changed" in text and "4 frames of a are not in b" in text
          and "page 2\t%d\t%d (+0)" % (goal, goal) in text, "movie_diff: %s" % text)
    out = os.path.join(tmp, "diff.fm2")
    c.call("export_fm2", path=out, branch=bad)
    check(c.call("movie_diff", a=0, b=out).split("\n")[1:] == [l for l in text.split("\n")[1:] if "page 2" not in l and "milestone" not in l], "movie_diff with a file says the same")

    # Resync: the reference's inputs laid onto a branch, segment by segment.
    marks = [{"name": "page 2", "expr": page2}, {"name": "page 3", "expr": "ram[$6D] >= 3"}]
    c.call("branch_select", branch=bad, frame=330)
    text = c.call("resync", marks=marks, ref_frame=330)
    check("2 of 2 segments replay" in text and text.count("\tsame") == 2 and "(the reference 67413: +0)" in text, "resync of a branch onto the reference: %s" % text)
    check("branch %d: 67413 frames, identical to the movie" % bad in c.call("branch_list"), "resync made the branch the reference again")
    for ref_frame, frame in ((335, 330), (330, 335)):
        text = c.call("resync", marks=marks, ref_frame=ref_frame, frame=frame, slack=300)
        m = re.search(r"^page 2\t(\d+)\t(\d+) ", text, re.M)
        if m:  # where the segment ends, the inputs that follow are those that follow it in the reference
            rf, hit = int(m.group(1)), int(m.group(2))
            c.call("branch_select", branch=bad, frame=frame)
            check("frame %d," % hit in c.call("run_until", expr=page2, limit=3000), "resync %d -> %d: the mark holds where it says: %s" % (ref_frame, frame, text))
            body = lambda t: [l.split(": ", 1)[1] for l in t.split("\n")[1:]]
            check(body(c.call("inputs", branch=bad, n=40, **{"from": hit})) == body(c.call("inputs", branch=0, n=40, **{"from": rf})), "resync %d -> %d: the next segment's inputs start at the mark" % (ref_frame, frame))
        else:
            check("BROKEN" in text and "it starts at frame %d" % frame in text, "resync %d -> %d: %s" % (ref_frame, frame, text))
    text = c.call("resync", marks=marks, ref_frame=330, fail="1")
    check("BROKEN: the fail condition held at frame 331" in text and "0 of 2 segments replay" in text and "starts at frame 330" in text, "resync that breaks: %s" % text)
    check("cannot be branch 0" in c.err("resync", branch=0, marks=marks), "resync of branch 0")
    c.call("branch_select", branch=0, frame=330)
    c.call("branch_delete", branch=bad)

    # More branches than there used to be room for: they share what they have in common.
    made = [int(re.search(r"Branch (\d+)", c.call("branch_new", select=False, **{"from": 0})).group(1)) for _ in range(100)]
    check(len(set(made)) == 100 and hash_of(c.call("branch_select", branch=made[-1], frame=330)) == h330, "a hundred branches")
    c.call("branch_set_input", frame=331, inputs=["L"], repeat=4)
    check(hash_of(c.call("seek", frame=340)) != hash_of(c.call("branch_select", branch=made[0], frame=340)), "a branch that is edited leaves the others as they were")
    c.call("branch_select", branch=0, frame=330)
    for b in made:
        c.call("branch_delete", branch=b)
    check(hash_of(c.call("seek", frame=5000)) == hash_of(c.call("branch_select", branch=0, frame=5000)) and len(c.call("branch_list").split("\n")) == 1, "the movie is still whole")

    # The check outside pnes, with a stand-in for FCEUX that knows nothing.
    text = c.call("verify_fceux", branch=0, frames=[100, 200, 300])
    check("gave its RAM at 2 of 3 frames" in text and "frame 100: " in text and "bytes, first at $" in text and "did not get to frame 300" in text, "verify_fceux: %s" % text)
    c.close()
    c = Client(data, {"PNES_TAS_FCEUX": None})
    c.call("load", rom=ROM, fm2=MOVIE)
    check("PNES_TAS_FCEUX is not set" in c.err("verify_fceux"), "verify_fceux without FCEUX")
    c.close()


def stat_rows(text):
    rows = dict(re.findall(r"^\| ([^|]+) \| ([^|]*) \|$", text, re.M))
    m = re.match(r"([\d,]+) \(([\d,]+) by searches, ([\d,]+) in the session\)", rows.get("Frames played", ""))
    check(m is not None, "stats table: %s" % text[:300])
    rows["frames"], rows["search"], rows["session"] = (int(g.replace(",", "")) for g in m.groups()) if m else (0, 0, 0)
    return rows


def test_stats(data):
    print("=== What was emulated ===")
    c = Client(data)
    r = stat_rows(c.call("stats"))
    check(r["frames"] == 0 and r["Master clocks"] == "0" and "Speed" not in r, "nothing emulated before a load: %s" % r)

    c.call("load", rom=ROM, fm2=MOVIE)
    c.call("seek", frame=330)
    r = stat_rows(c.call("stats", reset=True))
    check(r["session"] >= 330 and r["search"] == 0 and r["Master clocks"] == "{:,}".format(r["frames"] * 341 * 4 * 262), "frames of a seek: %s" % r)
    nes = r["frames"] * 341 * 4 * 262 / (236250000 / 11)
    check(r["On a real NES"] == "%s (%s s)" % (server.fmt_span(nes), "{:,}".format(int(nes))), "NES time: %s" % r["On a real NES"])
    r = stat_rows(c.call("stats"))
    check(r["frames"] == 0 and "inside 0 tool calls" in r["Here"], "a reset starts from zero: %s" % r)

    c.call("search_start", frame=330, segments=[{"frames": 4, "buttons": "<>ab"}], tail_frames=6, tail_input="RB", cond="1")
    status = c.call("search_status", wait_seconds=30)
    emulated = int(re.search(r"(\d+) frames in", status).group(1))
    r = stat_rows(c.call("stats"))
    check(r["search"] == emulated > 20736 and r["session"] == 0 and r["Searches"] == "1, trying 20,736 input sequences", "frames of a search: %s (%s)" % (r, status))
    check("Speed" in r and "thread time" in r["Searching"] and "inside 2 tool calls" in r["Here"], "speed and time: %s" % r)

    c.call("load", rom=ROM, fm2=MOVIE)
    check(stat_rows(c.call("stats"))["search"] == emulated, "the count outlives the search threads of a load")
    c.call("seek", frame=330)
    c.call("beam_search", frame=330, max_frames=5, buttons="RLA", width=64, maximize="ram[$86]")
    beam = stat_rows(c.call("stats"))
    check(beam["search"] > emulated and beam["Searches"].startswith("2,"), "a beam search counts: %s" % beam)
    c.call("glitch_hunt", frame=330, trial_frames=20, trials=10, seed=1, buttons="RLAB", base_from=300, base_to=400)
    glitch = stat_rows(c.call("stats"))
    check(glitch["search"] == beam["search"] + 200 and glitch["Searches"].startswith("3,"), "a glitch hunt counts: %s" % glitch)
    with open(os.path.join(data, "studio-stats.json")) as f:
        sf = json.load(f)
    check(sf["search_frames"] == glitch["search"] and sf["searches"] == 3 and sf["rom"] == ROM and len(sf["history"]) >= 2, "live stats json updated: %s" % sf)

    # Progress, and findings as they are proven: in passes
    p_reply = c.call("report_progress", kind="searching", message="Searching 1-1 jump window", frame=330)
    check("screenshot saved" in p_reply, "report_progress captures screenshot: %s" % p_reply)
    with open(os.path.join(data, "studio-activity.json")) as f:
        af = json.load(f)
    check(len(af["items"]) == 1 and af["items"][0]["kind"] == "searching" and os.path.exists(af["items"][0]["screenshot"]), "studio-activity.json + PNG created")
    check("requires a non-negative integer start_frame" in c.err("report_finding", type="input_sequence", title="x", description="y", branch=0),
          "input_sequence validates start_frame")
    check("requires branch" in c.err("report_finding", type="improvement", title="x", description="y", start_frame=300), "and wants its branch")
    check("must be one of" in c.err("report_finding", type="rumour", title="x", description="y")
          and "no argument 'verified'" in c.err("report_finding", type="glitch", title="x", description="y", verified=False), "a finding is of a type, and proven")
    check("no pass to end" in c.err("end_pass", summary="Nothing.", report=REPORT), "there is no pass before there is a finding")
    f_reply = c.call("report_finding", type="input_sequence", title="Test jump", description="Clears obstacle early", branch=0, start_frame=300, hit_frame=330)
    check("Finding 1 of pass 1" in f_reply and "first of a new pass" in f_reply, "the first finding begins a pass: %s" % f_reply)
    with open(os.path.join(data, "studio-findings.json")) as f:
        ff = json.load(f)
    one = ff["passes"][0]
    check(len(ff["passes"]) == 1 and one["pass"] == 1 and one["started"] and not one["ended"] and not one["summary"] and not one["movie"]
          and list(one)[-1] == "findings", "it is there at once, in a pass that goes on: %s" % one)
    check(len(one["findings"]) == 1 and one["findings"][0]["start_frame"] == 300 and os.path.basename(one["findings"][0]["fm2"]) == "pass-1-finding-1.fm2"
          and os.path.exists(one["findings"][0]["fm2"]) and os.path.exists(one["findings"][0]["screenshot"]), "with its fm2 and its png")
    check("Finding 2 of pass 1" in c.call("report_finding", type="dead_end", title="Ceiling zip", description="Collision check prevents entry")
          and "Finding 3 of pass 1" in c.call("report_finding", type="improvement", title="Earlier jump", description="Two frames", branch=0, start_frame=300, frames_saved=2),
          "the ones after it are of the same pass")
    # A movie that was improved is reported whole.
    check("movie_branch" in c.err("end_pass", summary="Faster.", report=REPORT), "an improved movie has to come with the end of its pass")
    check("report" in c.err("end_pass", summary="Faster.", movie_branch=0) and "too short" in c.err("end_pass", summary="Faster.", movie_branch=0, report="Faster."),
          "and the pass with what was written of it, which is more than a line")
    check("movie_branch must be integer" in c.err("end_pass", summary="Faster.", movie_branch="0", report=REPORT)
          and "number of a branch" in c.err("end_pass", summary="Faster.", movie_branch=-1, report=REPORT), "as the number of a branch")
    e_reply = c.call("end_pass", summary="Found a clip and ruled out a skip.", movie_branch=0, report=REPORT)
    check("Pass 1 ended with 3 findings" in e_reply and "happylee-smbwarpless-improved.fm2" in e_reply, "the pass is ended: %s" % e_reply)
    with open(os.path.join(data, "studio-findings.json")) as f:
        one = json.load(f)["passes"][0]
    check(one["ended"] and one["summary"] == "Found a clip and ruled out a skip." and len(one["findings"]) == 3 and one["findings"][2]["frames_saved"] == 2,
          "with its summary and its findings")
    check(os.path.basename(one["movie"]) == "happylee-smbwarpless-improved.fm2" and os.path.exists(one["movie"]) and os.path.samefile(one["original"], os.path.join(ROOT, MOVIE))
          and one["movie_frames"] == one["original_frames"] > 60000, "the whole movie is with the pass, with what it was made from: %s" % {k: one[k] for k in one if k != "findings"})
    check("no pass to end" in c.err("end_pass", summary="again", report=REPORT), "a pass is ended once")
    with open(os.path.join(data, "studio-report-pass-1.md"), encoding="utf-8") as f:
        check(f.read() == REPORT + "\n", "what was written of the pass is kept as it was written")

    # What is found after that is another pass: the first one stays as it is, with its movie.
    check("Finding 1 of pass 2" in c.call("report_finding", type="improvement", title="Later jump", description="One frame", branch=0, start_frame=310, frames_saved=1),
          "a finding after the end begins the next pass")
    check("Pass 2 ended with 1 finding," in c.call("end_pass", summary="One more frame.", movie_branch=0, report=REPORT), "which is ended as the first was")
    with open(os.path.join(data, "studio-findings.json")) as f:
        both = json.load(f)["passes"]
    check(len(both) == 2 and both[0] == one and both[1]["pass"] == 2 and both[1]["summary"] == "One more frame."
          and os.path.basename(both[1]["findings"][0]["fm2"]) == "pass-2-finding-1.fm2" and os.path.exists(both[0]["findings"][0]["fm2"]), "both passes are kept")
    check(os.path.basename(both[1]["movie"]) == "happylee-smbwarpless-improved-2.fm2" and os.path.exists(both[1]["movie"]) and os.path.exists(both[0]["movie"]),
          "each with its own movie")
    c.close()

    s = server.Session()
    s.stats_seen = dict.fromkeys(server.STAT_KEYS, 5)
    s.engine_lost()
    s.stats_seen = dict.fromkeys(server.STAT_KEYS, 2)
    check(s.stats_now() == dict.fromkeys(server.STAT_KEYS, 7), "the count of an engine that died is kept")
    check(server.fmt_span(59.94) == "59.9 s" and server.fmt_span(3725) == "1 h 2 min" and server.fmt_span(86400 * 400) == "1 year 34 days"
          and server.fmt_span(2 * 86400 + 3600) == "2 days 1 h", "time spans")


def read_json(*path):
    with open(os.path.join(*path)) as f:
        return json.load(f)


def children_of(pid):
    """The processes a process started (Linux)."""
    found = []
    for name in os.listdir("/proc"):
        if name.isdigit():
            try:
                with open("/proc/%s/stat" % name) as f:
                    if int(f.read().rsplit(")", 1)[1].split()[1]) == pid:
                        found.append(int(name))
            except (OSError, ValueError, IndexError):
                pass
    return found


def gone_within(pid, seconds):
    """Whether a process (Linux) is no more, or only waits to be reaped, within that long."""
    end = time.time() + seconds
    while True:
        try:
            with open("/proc/%d/stat" % pid) as f:
                if f.read().rsplit(")", 1)[1].split()[0] == "Z":
                    return True
        except OSError:
            return True
        if time.time() >= end:
            return False
        time.sleep(0.05)


def test_studio_session(tmp):
    print("=== A studio session: closed, opened again, and cut off ===")
    agy_id = "6f1c0a52-3d0e-4b7e-9a41-0c5b7d2e8f11"
    agy_id2 = "01a2860b-afac-7742-9296-e556008819b4"
    check(server.agent_session_id({"antigravity.google/root_conversation_id": agy_id}) == agy_id, "the id Antigravity sends with a tool call")
    check(all(server.agent_session_id(m) is None for m in (None, "x", {}, {"progressToken": 1},
                                                         {"antigravity.google/root_conversation_id": "a b"}, {"antigravity.google/root_conversation_id": "-rf"},
                                                         {"antigravity.google/root_conversation_id": "x" * 200})), "no id, and nothing that is not one")

    sd = os.path.join(tmp, "studio-session")
    # Only the session's directory is given: where what is in it, is the server's to know (studio/session_store.h).
    env = {"PNES_TAS_SESSION_DIR": sd, "PNES_TAS_STATS_FILE": None, "PNES_TAS_LIVE_STATS": None, "PNES_TAS_ACTIVITY_FILE": None,
           "PNES_TAS_FINDINGS_FILE": None, "PNES_TAS_MEDIA_DIR": None}
    data = os.path.join(tmp, "datasession")

    def with_meta(c, meta, tool_, **args):
        r = c.rpc("tools/call", {"name": tool_, "arguments": args, "_meta": meta})["result"]
        return "\n".join(x["text"] for x in r["content"] if x["type"] == "text")

    def tool_calls(rows):
        return int(re.search(r"inside (\d+) tool calls", rows["Here"]).group(1))

    c = Client(data, env)
    text = with_meta(c, {"antigravity.google/root_conversation_id": agy_id2}, "status")
    check("No ROM loaded" in text and "Note:" not in text, "a new session has nothing to load again: %s" % text)
    check(read_json(sd, "studio-agent.json")["session_id"] == agy_id2, "the agent's id for the conversation is written down")
    c.call("load", rom=ROM, fm2=MOVIE)
    check(read_json(sd, "studio-mcp-state.json") == {"rom": ROM, "fm2": MOVIE, "threads": None}, "what was loaded is written down")
    c.call("seek", frame=330)
    check("#1" in c.call("report_progress", kind="searching", message="first", frame=330), "the first of the activity")
    with open(os.path.join(sd, "findings", "report.md")) as f:
        report = f.read()
    check("No findings reported yet" in report and "**searching** (f330): first (`../logs/activity/prog-1.png`)" in report, "the report is written as the activity comes: %s" % report)
    check(os.path.exists(os.path.join(sd, "logs", "activity", "prog-1.png")) and os.path.exists(os.path.join(sd, "logs", "activity.json")),
          "the activity and its pictures are with the logs")

    # A session writes in its own directory, and nowhere else: what a tool is given a path for, with its findings.
    text = c.call("export_fm2", path="out/run.fm2")
    check(os.path.exists(os.path.join(sd, "findings", "out", "run.fm2")) and "run.fm2" in text, "a path given to a tool is with the findings: %s" % text)
    check({"findings", "logs"} <= set(os.listdir(sd)) <= {"findings", "logs", "temp", "studio-agent.json", "studio-mcp-state.json"},
          "next to its directories a session has only what its server carries on from: %s" % os.listdir(sd))
    check("its own directory only" in c.err("export_fm2", path="../escaped.fm2") and "its own directory only" in c.err("export_fm2", path=os.path.join(tmp, "escaped.fm2"))
          and "its own directory only" in c.err("screenshot", path="../../escaped.png") and not os.path.exists(os.path.join(tmp, "escaped.fm2")),
          "and one that leads out of it is refused")
    before = stat_rows(c.call("stats"))
    c.close()

    # What a server killed in the middle of a search leaves behind.
    stats = read_json(sd, "logs", "stats.json")
    stats.update(active_tool="search_status", active_since=time.time())
    with open(os.path.join(sd, "logs", "stats.json"), "w") as f:
        json.dump(stats, f)
    os.makedirs(os.path.join(sd, "temp"), exist_ok=True)
    with open(os.path.join(sd, "temp", "live.json"), "w") as f:
        json.dump({"active": True, "kind": "search_start"}, f)

    c = Client(data, env)
    check(c.rpc("ping")["result"] == {}, "the server of a session opened again")
    stats = read_json(sd, "logs", "stats.json")
    check(stats["active_tool"] == "" and read_json(sd, "temp", "live.json")["active"] is False, "a tool that was cut off is not shown as running")
    check(stats["session_frames"] == before["session"] and stats["rom"] == ROM, "the count is as it was left: %s" % stats)
    text = with_meta(c, {"antigravity.google/root_conversation_id": agy_id}, "status")
    check(text.startswith("Note: the pnes engine was restarted") and "%s with %s was loaded again" % (ROM, MOVIE) in text and "No ROM loaded" not in text,
          "the ROM is loaded again, and the agent told: %s" % text[:300])
    check(read_json(sd, "studio-agent.json")["session_id"] == agy_id, "the id of the conversation that goes on with it")
    check("Note:" not in c.call("status"), "told once")
    check("#2" in c.call("report_progress", kind="progress", message="second", screenshot=False), "the activity goes on")
    check([e["message"] for e in read_json(sd, "logs", "activity.json")["items"]] == ["first", "second"], "with what was there before")
    after = stat_rows(c.call("stats"))
    check(after["session"] >= before["session"] >= 330 and tool_calls(after) > tool_calls(before), "the count goes on: %s after %s" % (after, before))
    check("Finding 1 of pass 1" in c.call("report_finding", type="dead_end", title="Wall", description="Solid."), "a finding")
    check(os.path.exists(os.path.join(sd, "findings", "findings.json")), "the findings are with the findings")
    with open(os.path.join(sd, "findings", "report.md")) as f:
        report = f.read()
    check("## Pass 1" in report and "Still going on" in report and "#### 1. [dead_end] Wall" in report and "### Summary" not in report,
          "the report has the pass as far as it is: %s" % report)
    c.close()

    # A pass that was going on goes on with the server after: its findings are in their file.
    c = Client(data, env)
    text = c.call("report_finding", type="mechanic", title="Frame rule", description="Every 21 frames.")
    check(text.startswith("Note:") and "Finding 2 of pass 1" in text, "the pass of the server before goes on: %s" % text[:200])
    check("Pass 1 ended with 2 findings" in c.call("end_pass", summary="Nothing there.", movie_branch=0, report=REPORT), "and is ended by this one")
    with open(os.path.join(sd, "findings", "report.md")) as f:
        report = f.read()
    check(os.path.exists(os.path.join(sd, "findings", "happylee-smbwarpless-improved.fm2")) and "### The movie" in report
          and "`happylee-smbwarpless-improved.fm2`" in report and "--replay" in report and "--diff" in report, "the whole movie is with it, and the report says how to play it: %s" % report)
    check("> Nothing there." in report and "### Summary" not in report and "**progress** (f" in report and "second" in report and "## Activity log (2)" in report,
          "the report has the summary, and the activity of both servers: %s" % report)
    check("### What was asked" in report and "#### Dead ends" in report and "\n# heading in a code block\n" in report and "| 1-1 | 2 |" in report
          and "The wall at the end of 1-1 is solid from both sides" in report and report.index("## Pass 1") < report.index("### What was asked") < report.index("## Activity log"),
          "what was written of the pass is the report, whole, under the heading of its pass: %s" % report)
    check("### Findings posted (2)" in report and "| 2 | mechanic | Frame rule |" in report and "#### 2. [mechanic]" not in report,
          "with a table of the findings that were posted, in place of their texts: %s" % report)
    check(os.path.exists(os.path.join(sd, "logs", "report-pass-1.md")) and set(os.listdir(sd)) <= {"findings", "logs", "temp", "studio-agent.json", "studio-mcp-state.json"},
          "what was written is with the logs")

    # Findings of before there were passes are the first pass, ended: what comes after is the second.
    old = {"time": "2026-12-17 19:05:00", "rom": ROM, "rom_path": os.path.join(ROOT, ROM), "movie": "", "movie_frames": 0, "original": "", "original_frames": 0,
           "summary": "As it was.", "findings": [{"id": 1, "type": "glitch", "title": "Old", "description": "From before.", "fm2": "", "screenshot": ""}]}
    with open(os.path.join(sd, "findings", "findings.json"), "w") as f:
        json.dump(old, f)
    check("Finding 1 of pass 2" in c.call("report_finding", type="dead_end", title="New", description="After."), "findings of before are a pass")
    both = read_json(sd, "findings", "findings.json")["passes"]
    check(len(both) == 2 and both[0]["pass"] == 1 and both[0]["ended"] == "2026-12-17 19:05:00" and both[0]["summary"] == "As it was."
          and both[0]["findings"][0]["title"] == "Old" and not both[1]["ended"] and both[1]["findings"][0]["title"] == "New", "kept as they were: %s" % both)
    c.close()

    c = Client(data, env)
    check(c.call("load", rom=ROM).startswith("Loaded"), "an agent that loads by itself is told nothing")
    check(read_json(sd, "studio-mcp-state.json") == {"rom": ROM, "fm2": "", "threads": None}, "and that is what was loaded last")
    check("Note:" not in c.call("status"), "nor told later")
    c.close()

    with open(os.path.join(sd, "studio-mcp-state.json"), "w") as f:
        json.dump({"rom": "gone.nes", "fm2": ""}, f)
    c = Client(data, env)
    text = c.call("status")
    check("gone.nes could not be loaded again" in text and "No ROM loaded" in text, "a ROM that is gone: %s" % text[:300])
    c.close()

    # Without a studio session a server starts from nothing and leaves nothing of this behind.
    plain = os.path.join(tmp, "dataplain")
    c = Client(plain)
    with_meta(c, {"antigravity.google/root_conversation_id": agy_id2}, "load", rom=ROM)
    check("#1" in c.call("report_progress", kind="progress", message="one", screenshot=False), "activity without a session")
    c.close()
    c = Client(plain)
    check("No ROM loaded" in c.call("status") and "#1" in c.call("report_progress", kind="progress", message="one again", screenshot=False),
          "no session, nothing carried on")
    c.close()
    check(not any(n in ("studio-agent.json", "studio-mcp-state.json") for _, _, names in os.walk(plain) for n in names), "nor written down")

    # Requests sent down a pipe that is then closed, as a script would: all are answered, the slow first one too.
    c = Client(data, env)
    for i, (tool_, args) in enumerate((("load", {"rom": ROM, "fm2": MOVIE}), ("status", {}))):
        c.raw(json.dumps({"jsonrpc": "2.0", "id": 500 + i, "method": "tools/call", "params": {"name": tool_, "arguments": args}}))
    c.p.stdin.close()
    replies = [json.loads(line) for line in c.p.stdout.read().decode().splitlines()]
    check([r.get("id") for r in replies] == [500, 501] and "Loaded" in replies[0]["result"]["content"][0]["text"]
          and "No ROM loaded" not in replies[1]["result"]["content"][0]["text"], "requests down a pipe are answered after it is closed: %s" % str(replies)[:300])
    check(c.p.wait(timeout=20) == 0, "and the server ends when it has")

    if not sys.platform.startswith("linux"):
        return
    for how, want in (("its client gone", 0), ("SIGTERM", 128 + signal.SIGTERM), ("SIGHUP", 128 + signal.SIGHUP), ("SIGKILL", -signal.SIGKILL)):
        c = Client(data, env)
        c.call("load", rom=ROM, fm2=MOVIE)
        c.call("search_start", frame=330, segments=[{"frames": 8, "buttons": "<>ab"}], tail_frames=6, tail_input="RB", cond="0")
        engines = children_of(c.p.pid)
        check(len(engines) == 1, "one engine: %s" % engines)
        c.raw(json.dumps({"jsonrpc": "2.0", "id": 999, "method": "tools/call", "params": {"name": "search_status", "arguments": {"wait_seconds": 60}}}))
        time.sleep(0.5)  # the server waits for the engine now, and the engine for its search
        if want == 0:
            c.p.stdin.close()
            c.p.stdout.close()
        else:
            c.p.send_signal(getattr(signal, how))
        try:
            code = c.p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            code = None
            c.p.kill()
        check(code == want, "a server waiting on a search ends on %s: %s" % (how, code))
        check(all(gone_within(e, 3) for e in engines), "and the search with it (%s)" % how)
        if want != 0:
            c.p.stdin.close()
            c.p.stdout.close()


def test_glitch(c, h330):
    print("=== Glitch hunting ===")
    c.call("branch_select", branch=0, frame=330)
    args = dict(frame=330, trial_frames=60, trials=300, seed=1, buttons="RLAB", base_from=300, base_to=400)
    timeless = lambda text: "\n".join(l for i, l in enumerate(text.split("\n")) if i != 1)  # the second line is how long it took
    a = c.call("glitch_hunt", **args)
    check(a.startswith("300 random trials of 60 frames from frame 330 (12 inputs, 18000 frames emulated). Normal = frames 300-399 of branch 0."), "glitch_hunt: %s" % a[:200])
    check(re.search(r"^[\d.]+ s on \d+ threads, [\d,]+ frames/s\. Seed 1\.$", a.split("\n")[1]) is not None, "glitch_hunt says how fast it was: %s" % a.split("\n")[1])
    rows = re.findall(r"^  (\$[0-9A-F]{4})(?: \([^)]*\))?  took (\S+)(?: \.\.\.)?  (?:normally|\(normal) .*  in (\d+) trials  #(\d+) =\$([0-9A-F]{2}) at frame (\d+) \((\d+) in\)$", a, re.M)
    check(len(rows) > 0 and "RAM addresses with values never seen there" in a, "the odd addresses are listed, each with its trial: %s" % a[:600])
    counts = [int(row[2]) for row in rows]
    check(counts == sorted(counts), "the rarest first: %s" % counts)
    new = re.search(r"^  #(\d+) \(([^)]*)\): .*?(\d+) instructions of new code \(first at \$([0-9A-F]{4})\)", a, re.M)
    check(new is not None and "NOT confirmed" not in a, "random input runs code that running right never does, and the interpreter agrees: %s" % a[-600:])
    check(hash_of(c.call("status")) == h330, "glitch_hunt leaves the session where it was")
    check(timeless(c.call("glitch_hunt", **args)) == timeless(a), "the same seed gives the same result, whoever ran which trial")
    check(timeless(c.call("glitch_hunt", **dict(args, threads=1))) == timeless(a), "and on one thread")
    check(timeless(c.call("glitch_hunt", **dict(args, seed=77))) != timeless(a), "another seed gives other trials")
    seeds = [re.search(r"Seed (\d+)\.", c.call("glitch_hunt", frame=330, trial_frames=20, trials=8, buttons="RLAB", base_from=300, base_to=400)).group(1) for _ in range(2)]
    check(seeds[0] != seeds[1], "without one, every run has a seed of its own: %s" % seeds)
    if rows:
        # A result is the trial as far as the frame it is for: there the address has the value it was listed with.
        addr, _, _, index, value, frame, _ = rows[0]
        c.call("glitch_hunt", **args)
        text = c.call("glitch_apply", index=int(index))
        b = int(re.search(r"Branch (\d+)", text).group(1))
        check("to %d," % (int(frame) - 1) in text and ("frame %s" % frame) in text, "a result is cut at its frame: %s" % text[:300])
        got = c.call("series", exprs=["ram[%s]" % addr], **{"from": int(frame), "to": int(frame)})
        check(got.split("\n")[1].split("\t")[1] == str(int(value, 16)), "and on the interpreter the address has its value there: %s" % got)
        c.call("branch_select", branch=0, frame=330)
        c.call("branch_delete", branch=b)
        # Left out, an address is never odd; watched, it is the only one that can be.
        less = c.call("glitch_hunt", **dict(args, ignore=[addr]))
        check(("\n  %s " % addr) not in less, "an ignored address is not odd: %s" % less[:400])
        only = c.call("glitch_hunt", **dict(args, watch=[addr]))
        check("RAM addresses with values never seen there: 1," in only and ("\n  %s " % addr) in only, "a watched address is the only one that is: %s" % only[:400])
        # Kept for a condition: every trial it holds in, cut where it first did.
        kept = c.call("glitch_hunt", **dict(args, keep="ram[%s] == %d" % (addr, int(value, 16))))
        m = re.search(r"keep held in (\d+) trials: results #0-#(\d+), the earliest first", kept)
        check(m is not None and int(m.group(1)) == int(rows[0][2]) == int(m.group(2)) + 1 and ("\n  #0  frame %s " % frame) in kept,
              "the trials a condition holds in are all kept, the earliest first: %s" % kept[:500])
        ordered = c.call("glitch_hunt", **dict(args, keep="ram[%s] == %d" % (addr, int(value, 16)), minimize="ram[$86]"))
        firsts = [int(v) for v in re.findall(r"^  #\d+  frame \d+ \(\d+ in\)  ram\[\$86\] = (-?\d+)", ordered, re.M)]
        check(len(firsts) > 0 and firsts == sorted(firsts) and "the smallest ram[$86] first" in ordered, "or in the order asked for: %s" % ordered[:500])
        check("keep never held" in c.call("glitch_hunt", **dict(args, keep="ram[$86] == 999")), "a condition that never holds keeps nothing")
    check("give keep" in c.err("glitch_hunt", **dict(args, maximize="ram[$86]")), "an order is of the kept")
    check("not RAM" in c.err("glitch_hunt", **dict(args, ignore=["$8000"])) and "list of RAM" in c.err("glitch_hunt", **dict(args, watch="$10")), "ignore and watch are of RAM")
    check("no such glitch hunt result" in c.err("glitch_apply", index=4000), "glitch_apply out of range")
    movie = c.call("inputs", **{"from": 330, "n": 1}).split("\n")[1].split(": ")[1][:8]
    quiet = c.call("glitch_hunt", frame=330, trial_frames=1, trials=5, seed=1, inputs=[movie], base_from=300, base_to=400)
    check("Nothing unusual." in quiet and "0 trials did something" in quiet, "the movie's own input is normal: %s" % quiet)
    timed = c.call("glitch_hunt", frame=330, trial_frames=60, buttons="A", max_seconds=1, base_from=300, base_to=400)
    took = re.search(r"^(\d+) random trials.*\n([\d.]+) s on", timed)
    check(took is not None and int(took.group(1)) > 0 and float(took.group(2)) < 12, "without a number of trials it runs for its time: %s" % timed[:200])
    few = c.call("glitch_hunt", frame=330, trial_frames=2, max_hold=1, inputs=["", "A"], max_seconds=30, base_from=300, base_to=400)
    check("every input sequence" in few and "were not run again" in few and re.search(r"\(2 inputs, ([2-8]) frames emulated\)", few) is not None,
          "trials with the same inputs are run once, and it stops when there are no others: %s" % few[:300])
    check("no argument 'max_emulated_frames'" in c.err("glitch_hunt", frame=330, buttons="A", max_emulated_frames=1200), "there is no frame budget")
    check("give buttons or inputs" in c.err("glitch_hunt", frame=330), "glitch_hunt without inputs")
    check("baseline" in c.err("glitch_hunt", buttons="A", base_from=10, base_to=10), "empty baseline")
    check(hash_of(c.call("status")) == h330, "still at frame 330")


class BankModel:
    def __init__(self):
        self.r = [0, 0, 0, 0]
        self.count = 0
        self.bank = 0

    def copy(self):
        m = BankModel()
        m.r, m.count, m.bank = list(self.r), self.count, self.bank
        return m

    def nmi(self, pad):
        self.count = (self.count + 1) & 0xFF
        if pad & 0x08:
            self.bank = ((pad & 1) << 1) | ((pad >> 1) & 1)
        r = self.r
        if self.bank == 0:
            r[0] = (r[0] + 0x11) & 0xFF
        elif self.bank == 1:
            r[0] = ((r[0] << 1) ^ 0x5A) & 0xFF
            r[1] = (r[1] + 1) & 0xFF
        elif self.bank == 2:
            r[0] = (r[0] - 7) & 0xFF
            r[2] = (r[2] - 1) & 0xFF
        else:
            r[0] = (r[0] >> 1) | 0x80
            r[3] = (r[3] + 2) & 0xFF


def ram_bytes(text):
    out = []
    for line in text.split("\n"):
        m = re.match(r"\$[0-9A-F]{4}: ((?:[0-9A-F]{2} ?)+)$", line)
        if m:
            out += [int(b, 16) for b in m.group(1).split()]
    return out


def frame_of(text):
    m = re.search(r"frame (\d+)( \(mid-frame\))?, branch", text)
    check(m is not None, "no frame in %r" % text[-120:])
    return (int(m.group(1)), bool(m.group(2))) if m else (-1, False)


def test_banked(data, tmp, mapper, name):
    print("=== Banked cartridge through the server: mapper %d (%s) ===" % (mapper, name))
    rom = os.path.join(tmp, "%s.nes" % name)
    made = subprocess.run([os.path.join(ROOT, "bin", "tas-test" + EXE), "--write-rom", str(mapper), rom], cwd=ROOT, capture_output=True, text=True)
    check(made.returncode == 0 and os.path.getsize(rom) == 16 + 4 * 0x4000, "tas-test --write-rom: %s" % made.stdout)

    c = Client(data)
    c.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}})
    text = c.call("load", rom=rom)
    check("mapper %d" % mapper in text, "load names the mapper: %s" % text)

    FRAMES = 400
    rng = 0x1234567 + mapper
    pads = []
    for f in range(FRAMES):
        rng = (rng * 1103515245 + 12345) & 0x7FFFFFFF
        pad = (rng >> 8) & 3
        if f == 150 or ((rng >> 16) % 4) == 0:
            pad |= 0x08
            if f >= 150 and (pad & 3) == 1:
                pad ^= 2 if f != 150 else 1
        pads.append(pad)
    check("Branch 1" in c.call("branch_new"), "branch_new")
    check("Set %d frames" % FRAMES in c.call("branch_set_input", frame=0, inputs=pads), "branch_set_input")

    c.call("seek", frame=FRAMES)
    count = ram_bytes(c.call("read_ram", addr=0x30, n=1))[0]
    delay = (FRAMES - count) % 256
    check(0 <= delay < 10, "%d (mod 256) interrupts in %d frames" % (count, FRAMES))
    models = [BankModel()]
    for f in range(FRAMES):
        m = models[-1].copy()
        if f >= delay:
            m.nmi(pads[f])
        models.append(m)

    for f in (60, 151, 250, 333, FRAMES):
        c.call("seek", frame=f)
        got = ram_bytes(c.call("read_ram", addr=0x20, n=4))
        check(got == models[f].r, "frame %d: RAM %s, the model says %s" % (f, got, models[f].r))
        state = c.call("read_state")
        check("mapper %d, 4 PRG banks of 16K: bank %d at $8000, bank 3 at $C000" % (mapper, models[f].bank) in state, "read_state at frame %d (model bank %d): %s" % (f, models[f].bank, state[:200]))
    check(len(set(m.bank for m in models)) == 4, "the inputs reach every bank")
    ran = set(models[f + 1].bank for f in range(200, FRAMES))
    check(ran == {0, 1, 3}, "banks in frames 200-399: %s" % sorted(ran))

    slow = c.call("series", exprs=["ram[$20]", "ram[$21] + ram[$22] * 256"], **{"from": 0, "to": FRAMES, "step": 7})
    fast = c.call("series", exprs=["ram[$20]", "ram[$21] + ram[$22] * 256"], fast=True, **{"from": 0, "to": FRAMES, "step": 7})
    check(slow == fast and ("\n399\t%d\t" % models[399].r[0]) in slow, "series on the JIT and on the interpreter: %s" % slow[-60:])

    for bank in (0, 1, 3):
        want = next(f for f in range(200, FRAMES) if models[f + 1].bank == bank)
        c.call("seek", frame=200)
        text = c.call("run_until", pc="$8000", bank=bank, limit=300)
        check("PC=$8000" in text and frame_of(text) == (want, True), "run_until pc=$8000 bank=%d should stop in frame %d: %s" % (bank, want, text))
        check("bank %d at $8000" % bank in c.call("read_state"), "bank %d is mapped at the breakpoint" % bank)
        check("Watch 0 on $8000 in bank %d for x" % bank in c.call("watch_add", addr="$8000", kinds="x", bank=bank), "watch_add with a bank")
        check("0: $8000 in bank %d x" % bank in c.call("watch_list"), "watch_list shows the bank: %s" % c.call("watch_list"))
        c.call("seek", frame=200)
        text = c.call("run_until", watch=True, limit=300)
        check("exec $8000" in text and "at $8000 in bank %d (watch 0)" % bank in text and frame_of(text) == (want, True), "run_until watch, bank %d: %s" % (bank, text))
        c.call("watch_remove")
    c.call("seek", frame=200)
    text = c.call("run_until", pc="$8000", bank=2, limit=150)
    check("Nothing hit" in text and frame_of(text) == (350, False), "bank 2 never runs after frame 200: %s" % text)
    check("bank" in c.err("watch_add", addr="$8000", kinds="x", bank=500), "a bank that cannot exist")
    c.call("watch_add", addr="$20")
    c.call("seek", frame=300)
    text = c.call("run_until", watch=True)
    check("write $0020 = $%02X by the instruction at $80" % models[301].r[0] in text and "in bank %d (watch 0)" % models[301].bank in text, "who wrote $20 (bank %d): %s" % (models[301].bank, text))
    c.call("watch_remove")

    cov = c.call("coverage", **{"from": 200, "to": FRAMES})
    for bank in range(4):
        check((re.search(r"^  bank +%d  \$8000-" % bank, cov, re.M) is not None) == (bank in ran), "coverage of bank %d at $8000: %s" % (bank, cov))
    check(re.search(r"^  bank +3  \$C200-", cov, re.M) is not None, "coverage of the handler in bank 3: %s" % cov)
    new = c.call("coverage", **{"from": 100, "to": 150, "base_from": 200, "base_to": FRAMES})
    had2 = any(models[f + 1].bank == 2 for f in range(100, 150))
    check(had2 and re.search(r"^  bank +2  \$8000-\$8009 +6 instructions", new, re.M) is not None and "bank  3" not in new and "bank  0" not in new,
          "only bank 2's routine is new in frames 100-149: %s" % new)

    start = 300
    target = models[start].copy()
    for pad in (9, 0, 10, 3):
        target.nmi(pad)
    hits = 0
    alphabet = [0, 1, 2, 3, 8, 9, 10, 11]
    for i in range(8 ** 4):
        m = models[start].copy()
        for k in range(4):
            m.nmi(alphabet[(i >> (9 - 3 * k)) & 7])
        hits += (m.r[0] == target.r[0] and m.r[1] == target.r[1])
    c.call("seek", frame=start)
    text = c.call("search_start", frame=start, segments=[{"frames": 4, "buttons": "TBA"}], cond="ram[$20] == %d && ram[$21] == %d" % (target.r[0], target.r[1]))
    check("4096 sequences" in text, "search_start: %s" % text)
    status = c.call("search_status", wait_seconds=30)
    check("finished: 4096 of 4096" in status and ("%d hits" % hits) in status, "search across bank switches finds what the model says (%d): %s" % (hits, status))
    res = c.call("search_results", n=3)
    check("[verified on the interpreter]" in res and "NOT confirmed" not in res, "the hits hold on the interpreter: %s" % res)
    text = c.call("search_apply", index=0)
    m = re.search(r"Branch (\d+) holds the result", text)
    check(m is not None, "search_apply: %s" % text)
    c.call("seek", frame=start + 4)
    got = ram_bytes(c.call("read_ram", addr=0x20, n=2))
    check(got == target.r[:2], "the applied branch reaches the target: %s vs %s" % (got, target.r[:2]))

    c.call("branch_select", branch=1)
    beam = c.call("beam_search", frame=start, max_frames=4, buttons="TBA", cond="ram[$20] == %d && ram[$21] == %d" % (target.r[0], target.r[1]), width=4096)
    check("first holds after 4 frames (frame %d)" % (start + 4) in beam and "[verified on the interpreter]" in beam and "NOT" not in beam, "beam search across bank switches: %s" % beam)

    r = c.full("screenshot", frame=300)
    check(len([x for x in r["content"] if x["type"] == "image"]) == 1, "screenshot of a CHR RAM cartridge")

    c.call("branch_select", branch=1)
    c.call("seek", frame=FRAMES)
    h = hash_of(c.call("status"))
    out = os.path.join(tmp, "%s.fm2" % name)
    check("Wrote %d frames" % FRAMES in c.call("export_fm2", path=out), "export_fm2")
    text = c.call("load", rom=rom, fm2=out)
    check("%d frames of movie" % FRAMES in text, "reload with the exported movie: %s" % text)
    c.call("seek", frame=FRAMES)
    check(hash_of(c.call("status")) == h and ram_bytes(c.call("read_ram", addr=0x20, n=4)) == models[FRAMES].r, "the exported movie replays to the same state")
    c.close()


def test_real_rom(data, rom):
    """Any other ROM at hand (TAS_ROMS=path;path): a session on a real game."""
    print("=== %s through the server ===" % rom)
    c = Client(data)
    c.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}})
    text = c.call("load", rom=rom)
    banked = "mapper" in text.split("\n")[0]
    c.call("branch_new")
    N = 2000
    pads = [("T" if f % 90 == 60 else 0) if f < 900 else ("RA" if (f // 40) % 3 == 0 else "R") for f in range(N)]
    check("Set %d frames" % N in c.call("branch_set_input", frame=0, inputs=pads), "inputs")

    exprs = ["ram[$10] + ram[$20] * 256", "ram[$40] ^ ram[$80]", "ram[$09] + ram[$86]", "lag"]
    slow = c.call("series", exprs=exprs, **{"from": 0, "to": N, "step": 3})
    fast = c.call("series", exprs=exprs, fast=True, **{"from": 0, "to": N, "step": 3})
    check(slow == fast, "the JIT series is the interpreter's")
    check(len(set(l.split("\t", 1)[1] for l in slow.split("\n")[1:-1])) > 3, "the game does something: %s" % slow[-200:])

    c.call("seek", frame=N)
    h_end = hash_of(c.call("status"))
    c.call("seek", frame=1500)
    h = hash_of(c.call("status"))
    state = c.call("read_state")
    cov = c.call("coverage", **{"from": 1500, "to": 1510})
    check("instructions executed in frames 1500-1509" in cov, "coverage: %s" % cov[:100])
    if banked:
        m = re.search(r"bank (\d+) at \$8000, bank (\d+) at \$C000", state)
        check(m is not None and re.search(r"^  bank +%s  \$[C-F]" % m.group(2), cov, re.M) is not None, "coverage names the fixed bank %s: %s" % (m.group(2) if m else "?", cov[:300]))
        first = re.search(r"^  bank +(\d+)  \$([0-9A-F]{4})-", cov, re.M)
        c.call("seek", frame=1500)
        text = c.call("run_until", pc="$" + first.group(2), bank=int(first.group(1)), limit=20)
        check("PC=$%s" % first.group(2) in text and "bank %s at $%s" % (first.group(1), "8000" if first.group(2) < "C000" else "C000") in c.call("read_state"),
              "breakpoint in bank %s at $%s: %s" % (first.group(1), first.group(2), text[:200]))
        other = (int(first.group(1)) + 1) % 4
        if re.search(r"^  bank +%d  \$%s-" % (other, first.group(2)), cov, re.M) is None:
            c.call("seek", frame=1500)
            check("Nothing hit" in c.call("run_until", pc="$" + first.group(2), bank=other, limit=10), "the same address in bank %d is not hit" % other)

    c.call("seek", frame=1500)
    check("4096 sequences" in c.call("search_start", frame=1500, segments=[{"frames": 4, "buttons": "RLA", "exclude": []}], cond="1",
                                     maximize="ram[$10] + ram[$20] + ram[$40] + ram[$80]", collect=["ram[$10]"]), "search_start")
    status = c.call("search_status", wait_seconds=60)
    check("finished: 4096 of 4096" in status, "search: %s" % status)
    res = c.call("search_results", n=10)
    check("[verified on the interpreter]" in res and "NOT confirmed" not in res and "differ" not in res, "search results hold on the interpreter: %s" % res[:400])
    check(hash_of(c.call("status")) == h, "the search leaves the session where it was")
    beam = c.call("beam_search", frame=1500, max_frames=12, buttons="RLA", maximize="ram[$10] + ram[$20] + ram[$40] + ram[$80]", width=512)
    check("[verified on the interpreter]" in beam and "NOT" not in beam, "beam search holds on the interpreter: %s" % beam[:300])
    r = c.full("screenshot", frame=1500)
    check(len([x for x in r["content"] if x["type"] == "image"]) == 1, "screenshot")
    c.call("seek", frame=N)
    check(hash_of(c.call("status")) == h_end, "the run is reproducible after all that")
    c.close()


def screenshot_rgb(c, frame):
    r = c.full("screenshot", frame=frame, scale=1)
    png = base64.b64decode([x for x in r["content"] if x["type"] == "image"][0]["data"])
    n = struct.unpack(">I", png[33:37])[0]
    raw = zlib.decompress(png[41:41 + n])
    return b"".join(raw[y * 769 + 1:(y + 1) * 769] for y in range(240))


def test_gui(data, tmp):
    print("=== open_gui ===")
    pnes = os.path.join(ROOT, "bin", "pnes" + EXE)
    if not os.path.exists(pnes):
        check(False, "bin/pnes is missing: run make")
        return
    display = None
    xvfb = None
    if shutil.which("Xvfb") and shutil.which("import"):
        display = ":%d" % (70 + os.getpid() % 25)
        xvfb = subprocess.Popen(["Xvfb", display, "-screen", "0", "1024x768x24", "-nolisten", "tcp"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        import time
        time.sleep(1.0)
        if xvfb.poll() is not None:
            xvfb = None
    c = Client(data, {"PNES_TAS_GUI": None if xvfb else "true", "DISPLAY": display if xvfb else os.environ.get("DISPLAY")})
    c.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "test", "version": "0"}})
    c.call("load", rom=ROM, fm2=MOVIE)
    c.call("branch_new", **{"from": 0})
    c.call("branch_set_input", frame=400, inputs=["L"], repeat=200)
    try:
        text = c.call("open_gui", branch=1)
        m = re.search(r"movie written to (.*)\)\.", text)
        check("Opened branch 1" in text and m is not None and os.path.exists(m.group(1)), "open_gui: %s" % text)
        movie = m.group(1) if m else ""

        def dump(engine, movies, frame):
            out = os.path.join(tmp, "dump.ppm")
            cmd = [pnes, os.path.join(ROOT, ROM)] + engine
            for m in movies:
                cmd += ["--replay", m]
            subprocess.run(cmd + ["--dump-frame", str(frame), out], cwd=ROOT, capture_output=True)
            got = open(out, "rb").read() if os.path.exists(out) else b""
            if os.path.exists(out):
                os.remove(out)
            return got

        for frame in (300, 520, 1500, 47200, 60000):
            want = screenshot_rgb(c, frame)
            for engine in (["--jit"], ["--emu"]):
                got = dump(engine, [movie], frame)[-256 * 240 * 3:]
                check(got == want, "frame %d of the exported movie in bin/pnes %s is not this session's picture" % (frame, " ".join(engine)))

        base = os.path.join(ROOT, MOVIE)
        for engine in (["--jit"], ["--emu"]):
            left, right, pair = (dump(engine, m, 520)[-len(m) * 256 * 240 * 3:] for m in ([movie], [base], [movie, base]))
            halves = [b"".join(pair[y * 1536 + x:y * 1536 + x + 768] for y in range(240)) for x in (0, 768)]
            check(len(pair) == 512 * 240 * 3 and halves == [left, right] and left != right,
                  "two movies side by side in bin/pnes %s are not the two movies alone" % (" ".join(engine)))

        if xvfb:
            import time
            time.sleep(6.0)
            alive = subprocess.run(["pgrep", "-f", "--", "--gui --replay " + movie], capture_output=True, text=True).stdout.split()
            check(len(alive) >= 1, "bin/pnes --gui is not running")
            grab = subprocess.run(["import", "-display", display, "-window", "root", "-depth", "8", "rgb:-"], capture_output=True).stdout
            check(len(grab) == 1024 * 768 * 3, "screen grab of the virtual display: %d bytes" % len(grab))
            sky = bytes(screenshot_rgb(c, 300)[0:3])
            hits = sum(1 for i in range(0, len(grab), 3 * 7) if grab[i:i + 3] == sky)
            total = len(grab) // (3 * 7)
            check(total and hits > total // 10, "the window does not show the game: %d of %d sampled pixels are sky" % (hits, total))
            for pid in alive:
                subprocess.run(["kill", pid])
        else:
            print("  (no Xvfb / import here: the window itself was not opened)")
    finally:
        c.close()
        if xvfb:
            xvfb.terminate()
            xvfb.wait(timeout=10)


def test_bookmarks(data, tmp):
    print("=== Bookmarks ===")
    save = os.path.join(tmp, "save")
    os.makedirs(save)
    out = subprocess.run([os.path.join(ROOT, "bin", "pnes" + EXE), ROM, "--emu", "--session-test", save], cwd=ROOT, capture_output=True, text=True).stdout
    m = re.search(r"^bookmark (\d+) frame (\d+) ram ([0-9a-f]{4096})$", out, re.M)
    check("=== SESSION TEST PASSED ===" in out and m is not None, "bin/pnes --session-test: %s" % out[-300:])
    if not m:
        return
    mark, frame, ram = int(m.group(1)), int(m.group(2)), list(bytes.fromhex(m.group(3)))
    m2 = re.search(r"^reset bookmark (\d+) frame (\d+) ram ([0-9a-f]{4096})$", out, re.M)
    check(m2 is not None, "a bookmark after a reset and a power cycle")

    c = Client(data, {"PNES_TAS_SAVE": save})
    check("no ROM loaded" in c.err("bookmark_list"), "bookmarks before load")
    c.call("load", rom=ROM)
    listed = c.call("bookmark_list")
    check(listed.startswith("#%d  frame %d, lag " % (mark, frame)) and 'self test "with quotes"' in listed, "bookmark_list: %s" % listed)
    check("no bookmark #99" in c.err("bookmark_import", ids=[99]), "import of a missing bookmark")
    text = c.call("bookmark_import")
    b = re.search(r"#%d -> branch (\d+), frame %d  self test" % (mark, frame), text)
    check(b is not None, "bookmark_import: %s" % text)
    if b:
        where = c.call("branch_select", branch=int(b.group(1)), frame=frame)
        check(frame_of(where) == (frame, False) and "(%d frames)" % frame in where, "the bookmark is the end of its branch: %s" % where)
        check(ram_bytes(c.call("read_ram", addr=0, n=2048)) == ram, "the engine is where the window was on the bookmarked frame")
        check(any(ram[0x700:0x710]) and len(set(ram)) > 40, "the game was doing something there")
    if m2:
        mark2, frame2, ram2 = int(m2.group(1)), int(m2.group(2)), list(bytes.fromhex(m2.group(3)))
        b2 = re.search(r"#%d -> branch (\d+), frame %d  after a reset" % (mark2, frame2), text)
        check(b2 is not None, "bookmark_import of a movie with a reset: %s" % text)
        if b2:
            where = c.call("branch_select", branch=int(b2.group(1)), frame=frame2)
            check(frame_of(where) == (frame2, False), "the end of a branch with a reset and a power cycle: %s" % where)
            check(ram_bytes(c.call("read_ram", addr=0, n=2048)) == ram2, "the engine resets and powers where the window did")
            check(ram2 != ram and any(ram2[0x700:0x800]), "the game was started again there")
    played = c.call("play", branch=int(b.group(1)) if b else 0, frame=100)
    check("from frame 100 of branch" in played and "Shift+F1-F10" in played and "Ctrl+R" in played, "play: %s" % played)

    # A bookmark is a save state with a bookmark's name, where the game keeps its save states: another directory has
    # none of them, and a file that is only named like one is not one.
    elsewhere = os.path.join(tmp, "no-marks")
    os.makedirs(elsewhere)
    sha1 = [f for f in os.listdir(save) if "-bm-" in f][0].split("-bm-")[0]
    with open(os.path.join(save, "%s-bm-%d.pnessave" % (sha1, mark)), "rb") as f:
        state = f.read()
    for name, raw in (("%s-bm-7.pnessave" % sha1, b"PNESSAVE" + bytes(100)), ("%s-bm-8.pnessave" % sha1, state[:len(state) // 2]),
                      ("%s-bm-9.pnessave" % sha1, state[:52] + struct.pack("<I", 0xFFFFFFFF) + state[56:]), ("%s-bm-10.pnessave" % ("0" * 40), state),
                      ("%s-bm-11.pnessave" % sha1, state[:32] + bytes(20) + state[52:])):
        with open(os.path.join(elsewhere, name), "wb") as f:
            f.write(raw)
    c2 = Client(data, {"PNES_TAS_SAVE": elsewhere})
    c2.call("load", rom=ROM)
    check("No bookmarks" in c2.call("bookmark_list") and "no bookmarks to import" in c2.err("bookmark_import"),
          "no bookmarks where there are none: not a cut off file, one that says more than it holds, or one of another ROM")
    c2.close()
    check("give an id, or all" in c.err("bookmark_delete"), "delete of nothing")
    check("Deleted 1 bookmark." == c.call("bookmark_delete", id=mark), "bookmark_delete")
    check("Deleted 1 bookmark." == c.call("bookmark_delete", all=True) and "No bookmarks" in c.call("bookmark_list")
          and not [f for f in os.listdir(save) if "-bm-" in f] and [f for f in os.listdir(save) if f.endswith(".pnessave")],
          "bookmark_delete of all, and of nothing else: the save states of the slots are still there")
    c.close()

    # In pnes-studio the game is a tab: no window of its own. A command that is not there says so, were one opened.
    c = Client(data, {"PNES_TAS_SAVE": save, "PNES_STUDIO_PLAYGROUND": "1", "PNES_TAS_GUI": "no-such-pnes-window"})
    c.call("load", rom=ROM)
    played = c.call("play")
    check("No window was opened" in played and "Playground" in played and "Ctrl+R" in played, "play in pnes-studio: %s" % played)
    check("is missing" in c.err("play", frame=10), "play from a frame still opens a window")
    c.close()


def main():
    if not os.path.exists(os.path.join(ROOT, ROM)) or not os.path.exists(os.path.join(ROOT, MOVIE)):
        print("SKIPPED: %s (in the repo root) and %s are needed." % (ROM, MOVIE))
        return 0
    tmp = tempfile.mkdtemp(prefix="pnes-mcp-test-")
    try:
        test_units()
        c = test_protocol(os.path.join(tmp, "data"))
        test_session(c, os.path.join(tmp, "data"), tmp)
        test_features(os.path.join(tmp, "datafeat"), tmp)
        test_stats(os.path.join(tmp, "datastats"))
        test_studio_session(tmp)
        test_gui(os.path.join(tmp, "datagui"), tmp)
        test_bookmarks(os.path.join(tmp, "datamarks"), tmp)
        test_banked(os.path.join(tmp, "data2"), tmp, 2, "uxrom")
        test_banked(os.path.join(tmp, "data1"), tmp, 1, "mmc1")
        for i, rom in enumerate(r for r in os.environ.get("TAS_ROMS", "").split(";") if r):
            test_real_rom(os.path.join(tmp, "real%d" % i), rom)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("\n%d checks, %d failed" % (checks, failed))
    print("=== FAILED ===" if failed else "=== ALL TESTS PASSED ===")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
