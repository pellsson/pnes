#!/usr/bin/env python3
"""MCP server for pnes TAS tooling. No dependencies: speaks MCP (JSON-RPC over stdio, one
message per line) and drives bin/pnes-tas over a pipe."""

import base64
import hashlib
import json
import os
import random
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from urllib.parse import quote

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = ".exe" if os.name == "nt" else ""
ENGINE = os.environ.get("PNES_TAS_ENGINE", os.path.join(ROOT, "bin", "pnes-tas" + EXE))
DATA = os.environ.get("PNES_TAS_DATA", os.path.join(ROOT, "mcp", "data"))
SAVE = os.environ.get("PNES_TAS_SAVE", os.path.join(ROOT, "save"))  # where the game keeps its save states: bookmarks are some of them
# The directory of a pnes-studio session, which can be closed and opened again. With it set, what a session shows is
# kept there, and a server carries on from what the one before it left. Without it nothing is read back. A session
# writes nowhere else: pnes-studio gives a directory of it as SAVE too, and what is known about a ROM (DATA) is kept
# for every session of it.
SESSION_DIR = os.environ.get("PNES_TAS_SESSION_DIR", "")


def session_file(sub, name, flat):
    """Where a file of the session is: in one of the directories a pnes-studio session has (findings, bookmarks, logs,
    temp: studio/session_store.h), or without a session next to the save states, under the name it has there."""
    return os.path.join(SESSION_DIR, sub, name) if SESSION_DIR else os.path.join(SAVE, flat)


STATS_FILE = os.environ.get("PNES_TAS_STATS_FILE", session_file("logs", "stats.json", "studio-stats.json"))
LIVE_STATS_FILE = os.environ.get("PNES_TAS_LIVE_STATS", session_file("temp", "live.json", "studio-live.json"))
ACTIVITY_FILE = os.environ.get("PNES_TAS_ACTIVITY_FILE", session_file("logs", "activity.json", "studio-activity.json"))
FINDINGS_FILE = os.environ.get("PNES_TAS_FINDINGS_FILE", session_file("findings", "findings.json", "studio-findings.json"))
MEDIA_DIR = os.environ.get("PNES_TAS_MEDIA_DIR", session_file("logs", "activity", "studio-media"))  # the pictures of the activity
# What the user comes for: the findings with their movies and pictures, the report, and what the agent exports.
FINDINGS_DIR = os.path.join(SESSION_DIR, "findings") if SESSION_DIR else MEDIA_DIR
# What the agent wrote of a pass when it ended it, as it wrote it: report.md is put together from these.
PASS_REPORT_FILE = (os.path.join(SESSION_DIR, "logs", "report-pass-%d.md") if SESSION_DIR
                    else os.path.join(os.path.dirname(FINDINGS_FILE), "studio-report-pass-%d.md"))
AGENT_FILE = os.path.join(SESSION_DIR, "studio-agent.json") if SESSION_DIR else ""
STATE_FILE = os.path.join(SESSION_DIR, "studio-mcp-state.json") if SESSION_DIR else ""
STUDIO_PLAYGROUND = bool(os.environ.get("PNES_STUDIO_PLAYGROUND"))  # pnes-studio has the game in a tab of its own

PROGRESS_KINDS = ("research", "searching", "progress", "dead_end", "verifying")
FINDING_TYPES = ("input_sequence", "improvement", "glitch", "mechanic", "dead_end")
REPORT_MIN = 400  # characters: what is shorter is a summary, not the write-up of a pass

MASTER_HZ = 236250000 / 11  # the NTSC master clock: what a real NES gets through in a second
STAT_KEYS = ("search_frames", "session_frames", "searches", "sequences", "search_seconds", "thread_seconds")

BUTTONS = "RLDUTSBA"  # FM2 order; bit 7 .. bit 0
ALIASES = {"<": "L", ">": "R", "^": "U", "V": "D"}
KEYWORDS = {"ram", "ram16", "prev", "s8", "s16", "abs", "min", "max", "input", "input2", "frame", "lag", "sp", "pc", "a", "x", "y"}


class ToolError(Exception):
    pass


class RpcError(Exception):
    """No such method or tool."""


def parse_input(value):
    """An input byte from 'R.....B.', 'RB', '<a', '', '.', '$82', '0x82' or a number."""
    if isinstance(value, bool):
        raise ToolError("bad input %r" % (value,))
    if isinstance(value, int):
        if not 0 <= value <= 255:
            raise ToolError("input %d is not a byte" % value)
        return value
    text = str(value).strip()
    if text.startswith("$") or text.lower().startswith("0x"):
        try:
            n = int(text[1:] if text.startswith("$") else text[2:], 16)
        except ValueError:
            raise ToolError("bad input %r" % value)
        if not 0 <= n <= 255:
            raise ToolError("input %r is not a byte" % value)
        return n
    out = 0
    for ch in text:
        if ch in ". _-":
            continue
        ch = ALIASES.get(ch.upper(), ch.upper())
        if ch not in BUTTONS:
            raise ToolError("bad button %r in %r (buttons are R L D U T=start S=select B A, or < > ^ v)" % (ch, value))
        out |= 0x80 >> BUTTONS.index(ch)
    return out


def show_input(byte):
    return "".join(b if byte & (0x80 >> i) else "." for i, b in enumerate(BUTTONS))


def expand_segment(seg):
    """A search segment as (frames, [input bytes]).

    buttons: every combination of these buttons is tried (minus the excluded ones).
    always:  buttons held in every combination.
    exclude: combinations never pressed together; default left+right and up+down.
    inputs:  an explicit list instead of buttons."""
    if not isinstance(seg, dict):
        raise ToolError("a segment is an object: {frames, buttons | inputs, always, exclude}")
    frames = seg.get("frames", 1)
    if not isinstance(frames, int) or isinstance(frames, bool) or not 1 <= frames <= 64:
        raise ToolError("segment frames must be 1 to 64")
    always = parse_input(seg.get("always", ""))
    if "inputs" in seg:
        if "buttons" in seg:
            raise ToolError("a segment has buttons or inputs, not both")
        if not isinstance(seg["inputs"], list) or not seg["inputs"]:
            raise ToolError("segment inputs must be a non-empty list")
        raw = [parse_input(i) | always for i in seg["inputs"]]
    else:
        mask = parse_input(seg.get("buttons", ""))
        bits = [1 << i for i in range(8) if mask & (1 << i)]
        raw = []
        for n in range(1 << len(bits)):
            raw.append(sum(b for i, b in enumerate(bits) if n & (1 << i)) | always)
    excludes = seg.get("exclude", ["LR", "UD"])
    if not isinstance(excludes, list):
        raise ToolError("segment exclude must be a list such as [\"LR\", \"UD\"]")
    excludes = [parse_input(e) for e in excludes]
    out = []
    for v in raw:
        if any(e and (v & e) == e for e in excludes):
            continue
        if v not in out:
            out.append(v)
    if not out:
        raise ToolError("a segment has no inputs left after exclusions")
    out.sort(key=lambda v: (bin(v).count("1"), v))
    return frames, out


def png_from_rgba(raw, width, height, scale=1):
    rows = []
    for y in range(height):
        row = raw[y * width * 4:(y + 1) * width * 4]
        if scale > 1:
            row = b"".join(row[i:i + 4] * scale for i in range(0, len(row), 4))
        rgb = bytearray(len(row) // 4 * 3)
        rgb[0::3] = row[0::4]
        rgb[1::3] = row[1::4]
        rgb[2::3] = row[2::4]
        rows.extend([b"\x00" + bytes(rgb)] * scale)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width * scale, height * scale, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"".join(rows), 6))
            + chunk(b"IEND", b""))


def die_with_server():
    """On Linux, what the engine is to run before it starts: the kernel then kills it when this server goes, however
    it goes. A search runs for minutes without reading its input, so nothing else would end one. None elsewhere."""
    if not sys.platform.startswith("linux"):
        return None
    try:
        import ctypes
        prctl = ctypes.CDLL(None).prctl
    except (ImportError, OSError, AttributeError):
        return None
    server = os.getpid()

    def before_exec():
        prctl(1, int(signal.SIGKILL), 0, 0, 0)  # PR_SET_PDEATHSIG
        if os.getppid() != server:  # it went in between
            os._exit(1)

    return before_exec


class Engine:
    def __init__(self):
        self.proc = None

    def start(self):
        if self.proc and self.proc.poll() is None:
            return
        if not os.path.exists(ENGINE):
            raise ToolError("%s is missing: run `make && make mcp` (`make-windows.bat` on Windows) in %s" % (ENGINE, ROOT))
        env = dict(os.environ)
        if LIVE_STATS_FILE:
            env["PNES_TAS_LIVE_STATS"] = LIVE_STATS_FILE
        self.proc = subprocess.Popen([ENGINE], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=sys.stderr, cwd=ROOT, env=env,
                                     preexec_fn=die_with_server())

    def read_reply(self):
        """The engine's one line of reply. It can be minutes away, and the client can be gone before it comes: then
        nobody is there to read this server's output, which is the sign of it, and nothing else would end the search.
        Its input at an end is no such sign: requests sent down a pipe are all in before the first is answered."""
        out = self.proc.stdout
        if hasattr(select, "poll"):
            poller = select.poll()
            poller.register(out.fileno(), select.POLLIN)
            try:
                client = sys.stdout.fileno()
                poller.register(client, 0)  # an end that is closed is reported whatever is asked for
            except (OSError, ValueError):
                client = -1
            while True:
                events = dict(poller.poll())
                if out.fileno() in events:
                    break
                if events.get(client, 0) & (select.POLLHUP | select.POLLERR | select.POLLNVAL):
                    self.kill()
                    os._exit(0)
        return out.readline()

    def call(self, command, **args):
        self.start()
        parts = [command]
        for key, value in args.items():
            if value is None:
                continue
            if isinstance(value, bool):
                value = int(value)
            parts.append("%s=%s" % (key, quote(str(value), safe="")))
        try:
            self.proc.stdin.write((" ".join(parts) + "\n").encode())
            self.proc.stdin.flush()
            line = self.read_reply()
        except (BrokenPipeError, OSError):
            line = b""
        if not line:
            self.proc = None
            S.engine_lost()
            S.forget()
            raise ToolError("the engine died (state is lost: load the ROM again)")
        reply = json.loads(line)
        if not reply.get("ok"):
            raise ToolError(reply.get("error", "engine error"))
        if "branch" in reply:
            S.branch = reply["branch"]
        if "frame" in reply:
            S.frame = reply["frame"]
        return reply

    def stop(self):
        if self.proc and self.proc.poll() is None:
            try:
                self.proc.stdin.write(b"quit\n")
                self.proc.stdin.flush()
                self.proc.wait(timeout=5)
            except Exception:
                self.proc.kill()
        self.proc = None

    def kill(self):
        if self.proc and self.proc.poll() is None:
            self.proc.kill()


class Session:
    def __init__(self):
        self.engine = Engine()
        self.md5 = None
        self.banked = False
        self.rom = None
        self.movie = None
        self.movie_frames = 0
        self.sha1 = None
        self.labels = {}
        self.search = None
        # What has been emulated. The engine counts for as long as it lives; the count of one that died is kept here.
        self.stats_gone = dict.fromkeys(STAT_KEYS, 0)
        self.stats_seen = dict.fromkeys(STAT_KEYS, 0)
        self.stats_mark = dict.fromkeys(STAT_KEYS, 0)
        self.stats_since = time.time()
        self.frame_clocks = 0
        self.threads = 0
        self.tool_calls = 0
        self.tool_seconds = 0.0
        self.branch = 0
        self.frame = 0
        self.last_tool = ""
        self.history = []
        self.activity = []
        self.agent_session = None  # the agent CLI's id for its conversation, as last written to AGENT_FILE
        self.reload = None  # the arguments of the last load of the server before this one: see restore_session

    def read_stats(self):
        if self.engine.proc and self.engine.proc.poll() is None:
            r = self.engine.call("stats")
            self.stats_seen = {k: r[k] for k in STAT_KEYS}
            self.frame_clocks = r["frame_clocks"]
            self.threads = r["threads"]

    def engine_lost(self):
        for k in STAT_KEYS:
            self.stats_gone[k] += self.stats_seen[k]
            self.stats_seen[k] = 0

    def stats_now(self):
        return {k: self.stats_gone[k] + self.stats_seen[k] for k in STAT_KEYS}

    def stats_reset(self):
        self.stats_mark = self.stats_now()
        self.stats_since = time.time()
        self.tool_calls = 0
        self.tool_seconds = 0.0
        self.history = []

    def write_stats(self, active_tool=None, active_since=None, last_tool=None, delta_frames=0, delta_seconds=0.0, record=False):
        if not STATS_FILE:
            return
        if last_tool:
            self.last_tool = last_tool
        now = self.stats_now()
        t = {k: now[k] - self.stats_mark[k] for k in STAT_KEYS}
        total_frames = int(t["search_frames"] + t["session_frames"])
        if last_tool and record:  # every call of a tool, for as long as the session is
            fps = (delta_frames / delta_seconds) if delta_seconds > 0 else 0.0
            self.history.append({
                "ts": time.time(),
                "tool": last_tool,
                "delta_frames": int(delta_frames),
                "delta_seconds": round(delta_seconds, 3),
                "total_frames": total_frames,
                "fps": round(fps, 1),
            })
        payload = {
            "rom": os.path.basename(self.rom) if self.rom else "",
            "rom_path": self.rom or "",
            "branch": int(self.branch),
            "frame": int(self.frame),
            "search_frames": int(t["search_frames"]),
            "session_frames": int(t["session_frames"]),
            "searches": int(t["searches"]),
            "sequences": int(t["sequences"]),
            "search_seconds": round(float(t["search_seconds"]), 3),
            "thread_seconds": round(float(t["thread_seconds"]), 3),
            "frame_clocks": int(self.frame_clocks),
            "threads": int(self.threads),
            "tool_calls": int(self.tool_calls),
            "tool_seconds": round(float(self.tool_seconds), 3),
            "stats_since": float(self.stats_since),
            "updated_at": time.time(),
            "active_tool": active_tool or "",
            "active_since": float(active_since) if active_since else 0.0,
            "last_tool": self.last_tool,
            "history": self.history,
        }
        try:
            parent = os.path.dirname(STATS_FILE)
            if parent:
                os.makedirs(parent, exist_ok=True)
            tmp = STATS_FILE + ".tmp"
            with open(tmp, "w") as f:
                json.dump(payload, f)
            os.replace(tmp, STATS_FILE)
        except OSError:
            pass

    def forget(self):
        self.md5 = self.rom = self.sha1 = self.search = None
        self.movie = None  # the movie that was loaded with the ROM, and how long it is
        self.movie_frames = 0
        self.banked = False
        self.labels = {}

    def dir(self):
        if not self.md5:
            raise ToolError("no ROM loaded")
        path = os.path.join(DATA, self.md5)
        os.makedirs(path, exist_ok=True)
        return path

    def load_labels(self):
        try:
            with open(os.path.join(self.dir(), "labels.json")) as f:
                self.labels = json.load(f)
        except (OSError, ValueError):
            self.labels = {}

    def save_labels(self):
        path = os.path.join(self.dir(), "labels.json")
        with open(path + ".tmp", "w") as f:
            json.dump(self.labels, f, indent=1, sort_keys=True)
        os.replace(path + ".tmp", path)

    def expr(self, text):
        """Replace label names by their addresses."""
        if not isinstance(text, str) or not text.strip():
            raise ToolError("an expression is required")

        def sub(m):
            name = m.group(0)
            if name.lower() in KEYWORDS or name not in self.labels:
                return name
            return "$%X" % self.labels[name]["addr"]

        return re.sub(r"(?<![$\w])[A-Za-z_]\w*", sub, text)

    def addr(self, value):
        if isinstance(value, bool):
            raise ToolError("bad address %r" % (value,))
        if isinstance(value, int):
            n = value
        else:
            text = str(value).strip()
            if text in self.labels:
                n = self.labels[text]["addr"]
            else:
                try:
                    n = int(text[1:], 16) if text.startswith("$") else int(text, 0)
                except ValueError:
                    raise ToolError("bad address %r (a number, $hex or a label)" % value)
        if not 0 <= n <= 0xFFFF:
            raise ToolError("address %r is out of range" % value)
        return n

    def name_of(self, addr):
        for name, info in self.labels.items():
            if info["addr"] == addr:
                return name
        return None

    def where(self, r):
        if "frame" not in r:
            return ""
        return "frame %d%s, branch %d (%d frames), lag %d%s, hash %s" % (
            r["frame"], " (mid-frame)" if r.get("mid") else "", r["branch"], r["frames"], r["lag"],
            ", CPU JAMMED" if r.get("jammed") else "", r["hash"])


S = Session()


def fmt_addr(addr):
    name = S.name_of(addr)
    return "$%04X%s" % (addr, " (%s)" % name if name else "")


def fmt_line(line):
    text = line["text"]
    m = re.search(r"\$([0-9A-Fa-f]{2,4})", text)
    note = ""
    if m and "#" not in text:
        name = S.name_of(int(m.group(1), 16))
        if name:
            note = "  ; " + name
    here = S.name_of(line["addr"])
    return "%s$%04X  %-8s  %s%s" % ((here + ":\n") if here else "", line["addr"], line["bytes"].upper(), text, note)


def fmt_cpu(r):
    flags = "".join(c if r["p"] & (0x80 >> i) else c.lower() for i, c in enumerate("NV-BDIZC"))
    return "A=%02X X=%02X Y=%02X SP=%02X P=%02X [%s] PC=$%04X\nnext: %s" % (r["a"], r["x"], r["y"], r["sp"], r["p"], flags, r["pc"], fmt_line(r["next"]))


def fmt_bank(bank):
    """' in bank N' for ROM addresses of a banked cartridge, '' otherwise."""
    return " in bank %d" % bank if S.banked and bank is not None and bank >= 0 else ""


def fmt_hits(hits):
    return "\n".join("  %s %s%s = $%02X by the instruction at $%04X%s (watch %d)" % (
        h["kind"], fmt_addr(h["addr"]), fmt_bank(h.get("bank")) if h["kind"] != "exec" else "", h["value"], h["pc"], fmt_bank(h.get("pc_bank")), h["watch"]) for h in hits)


def t_load(a):
    rom = os.path.abspath(os.path.join(ROOT, a["rom"]))
    S.forget()  # a load that fails leaves the engine with nothing
    threads = a.get("threads")
    if threads is None and os.environ.get("PNES_TAS_THREADS", "").isdigit():  # several servers on one machine share its cores
        threads = int(os.environ["PNES_TAS_THREADS"])
    r = S.engine.call("load", rom=rom, fm2=os.path.abspath(os.path.join(ROOT, a["fm2"])) if a.get("fm2") else None, threads=threads)
    S.md5 = r["md5"]
    S.banked = bool(r.get("mapper"))
    S.rom = rom
    S.movie = os.path.abspath(os.path.join(ROOT, a["fm2"])) if a.get("fm2") else None
    S.movie_frames = r["frames"] if S.movie else 0
    with open(S.rom, "rb") as f:
        S.sha1 = hashlib.sha1(f.read()).hexdigest()
    S.search = None
    S.load_labels()
    S.reload = None
    atomic_write_json(STATE_FILE, {"rom": a["rom"], "fm2": a.get("fm2") or "", "threads": a.get("threads")})
    return "Loaded %s (md5 %s%s), %d frames of movie, %d search threads, %d labels.\n%s" % (
        a["rom"], r["md5"], ", mapper %d" % r["mapper"] if r.get("mapper") else "", r["frames"], r["threads"], len(S.labels), S.where(r))


def t_status(a):
    r = S.engine.call("status")
    if not r["loaded"]:
        return "No ROM loaded."
    return "%s (md5 %s), %d search threads.\n%s" % (r["rom"], r["md5"], r["threads"], S.where(r))


def fmt_count(n):
    return "{:,}".format(int(n))


def fmt_span(sec):
    """A length of time in its two largest units."""
    if sec < 60:
        return "%.1f s" % sec
    parts = []
    for name, size in (("year", 31557600), ("day", 86400), ("h", 3600), ("min", 60), ("s", 1)):
        n = int(sec // size)
        sec -= n * size
        if n or parts:
            parts.append("%d %s%s" % (n, name, "s" if name in ("year", "day") and n != 1 else ""))
        if len(parts) == 2:
            break
    return " ".join(parts)


def t_stats(a):
    S.read_stats()
    now = S.stats_now()
    t = {k: now[k] - S.stats_mark[k] for k in STAT_KEYS}
    frames = t["search_frames"] + t["session_frames"]
    clocks = frames * S.frame_clocks
    nes = clocks / MASTER_HZ
    rows = [("Frames played", "%s (%s by searches, %s in the session)" % (fmt_count(frames), fmt_count(t["search_frames"]), fmt_count(t["session_frames"]))),
            ("Master clocks", fmt_count(clocks)),
            ("On a real NES", "%s (%s s)" % (fmt_span(nes), fmt_count(nes))),
            ("Here", "%s since the count began, %s of it inside %d tool calls" % (fmt_span(time.time() - S.stats_since), fmt_span(S.tool_seconds), S.tool_calls)),
            ("Searching", "%s on the clock, %s of thread time, %d threads" % (fmt_span(t["search_seconds"]), fmt_span(t["thread_seconds"]), S.threads)),
            ("Searches", "%s, trying %s input sequences" % (fmt_count(t["searches"]), fmt_count(t["sequences"])))]
    if t["search_seconds"] > 0 and S.frame_clocks:
        fps = t["search_frames"] / t["search_seconds"]
        rows.insert(5, ("Speed", "%s frames a second while searching, %s times a real NES" % (fmt_count(fps), fmt_count(fps * S.frame_clocks / MASTER_HZ))))
    text = "| Emulated | |\n|---|---|\n" + "\n".join("| %s | %s |" % row for row in rows)
    if a.get("reset"):
        S.stats_reset()
        text += "\nThe count starts again from here."
    S.write_stats(last_tool="stats")
    return text


def t_seek(a):
    return S.where(S.engine.call("seek", frame=a["frame"]))


def t_run_frame(a):
    return S.where(S.engine.call("run", n=a.get("n", 1)))


def t_step(a):
    r = S.engine.call("step", n=a.get("n", 1), ignore_watches=a.get("ignore_watches", False))
    out = "Stopped after %d instructions: %s%s.\n" % (r["steps"], {"steps": "step count reached", "watch": "watch hit", "frame": "end of frame"}[r["reason"]],
                                                    " (the frame also ended)" if r["frame_ended"] and r["reason"] != "frame" else "")
    if r["hits"]:
        out += fmt_hits(r["hits"]) + "\n"
    return out + fmt_cpu(r) + "\n" + S.where(r)


def t_run_until(a):
    given = [k for k in ("expr", "pc", "watch") if a.get(k) not in (None, False)]
    if len(given) != 1:
        raise ToolError("give exactly one of expr, pc, watch")
    if "expr" in given:
        r = S.engine.call("until", expr=S.expr(a["expr"]), limit=a.get("limit"), fail=S.expr(a["fail"]) if a.get("fail") else None, fast=a.get("fast", False))
        return "%s after %d frames.\n%s" % ("Condition holds" if r["found"] else ("Stopped: the fail condition holds" if r.get("failed") else "Condition never held"),
                                            r["frames_run"], S.where(r))
    if a.get("fail") or a.get("fast"):
        raise ToolError("fail and fast go with expr")
    if "pc" in given:
        r = S.engine.call("until", pc=S.addr(a["pc"]), bank=a.get("bank"), limit=a.get("limit"))
    else:
        r = S.engine.call("until", watch=1, limit=a.get("limit"))
    out = "%s after %d instructions (%d frame ends).\n" % ("Stopped" if r["found"] else "Nothing hit", r["steps"], r["frames_run"])
    if r["hits"]:
        out += fmt_hits(r["hits"]) + "\n"
    return out + fmt_cpu(r) + "\n" + S.where(r)


def t_read_ram(a):
    addr = S.addr(a.get("addr", 0))
    n = a.get("n", 64)
    r = S.engine.call("ram", addr=addr, n=n)
    data = bytes.fromhex(r["data"])
    lines = []
    for off in range(0, len(data), 16):
        row = data[off:off + 16]
        lines.append("$%04X: %s" % (addr + off, " ".join("%02X" % b for b in row)))
    names = ["%s=$%02X" % (name, data[info["addr"] - addr]) for name, info in sorted(S.labels.items()) if addr <= info["addr"] < addr + len(data)]
    if names:
        lines.append("labels: " + ", ".join(names))
    return "\n".join(lines) + "\n" + S.where(r)


def t_read_state(a):
    r = S.engine.call("state")
    p = r["ppu"]
    out = [fmt_cpu(r), "cpu clock %d" % r["cpuclk"]]
    if r["mapper"]:
        out.append("mapper %d, %d PRG banks of %dK: bank %d at $8000, bank %d at $C000" % (r["mapper"], r["prg_banks"], r["bank_k"], r["prg"][0], r["prg"][1]))
    out += [
           "PPU ctrl=%02X mask=%02X status=%02X v=%04X t=%04X x=%d" % (p["ctrl"], p["mask"], p["status"], p["v"], p["t"], p["x"]),
           "palette " + p["palette"].upper()]
    oam = bytes.fromhex(p["oam"])
    shown = 0
    for i in range(64):
        y, tile, attr, x = oam[i * 4:i * 4 + 4]
        if y >= 0xEF:
            continue
        if shown == 0:
            out.append("sprites on screen (index: x, y, tile, attributes):")
        shown += 1
        out.append("  %2d: x=%3d y=%3d tile=%02X attr=%02X%s%s%s" % (i, x, y, tile, attr, " hflip" if attr & 0x40 else "", " vflip" if attr & 0x80 else "", " behind" if attr & 0x20 else ""))
    if not shown:
        out.append("no sprites on screen")
    return "\n".join(out) + "\n" + S.where(r)


def t_disasm(a):
    r = S.engine.call("disasm", addr=S.addr(a["addr"]) if "addr" in a else None, n=a.get("n", 16))
    return "\n".join(fmt_line(l) for l in r["lines"])


def t_inputs(a):
    n = a.get("n", 60)
    if not 1 <= n <= 2000000:
        raise ToolError("n is 1 to 2000000 frames")
    r = S.engine.call("inputs", **{"from": a.get("from"), "n": min(n, INPUTS_CHUNK), "branch": a.get("branch")})
    p1, p2, cmd = (bytes.fromhex(r[k]) for k in ("pad1", "pad2", "cmd"))
    if n > INPUTS_CHUNK:
        p1, p2, cmd = (x + y for x, y in zip((p1, p2, cmd), read_inputs(r["of_branch"], r["from"] + INPUTS_CHUNK, n - INPUTS_CHUNK)))
    lines = ["branch %d, %d frames. Buttons: %s (T=start, S=select)" % (r["of_branch"], r["length"], BUTTONS)]
    i = 0
    while i < len(p1):
        j = i
        while j + 1 < len(p1) and (p1[j + 1], p2[j + 1], cmd[j + 1]) == (p1[i], p2[i], cmd[i]):
            j += 1
        frame = r["from"] + i
        span = "%d" % frame if i == j else "%d-%d" % (frame, r["from"] + j)
        extra = (" pad2=" + show_input(p2[i]) if p2[i] else "") + (" reset" if cmd[i] & 1 else "") + (" power" if cmd[i] & 2 else "")
        lines.append("%13s: %s%s%s" % (span, show_input(p1[i]), extra, "  (x%d)" % (j - i + 1) if j > i else ""))
        i = j + 1
    return "\n".join(lines)


def t_watch_add(a):
    first = S.addr(a["addr"])
    last = S.addr(a["last"]) if "last" in a else first
    kinds = a.get("kinds", "w")
    r = S.engine.call("watch_add", first=first, last=last, kinds=kinds, bank=a.get("bank"))
    return "Watch %d on %s%s%s for %s. step and run_until(watch=true) stop on it." % (
        r["id"], fmt_addr(first), "-$%04X" % last if last != first else "", " in bank %d" % a["bank"] if a.get("bank") is not None else "", kinds)


def t_watch_remove(a):
    S.engine.call("watch_remove", id=a.get("id", -1))
    return "Removed." if "id" in a else "All watches removed."


def t_watch_list(a):
    r = S.engine.call("watch_list")
    if not r["watches"]:
        return "No watches."
    return "\n".join("%d: %s%s%s %s" % (w["id"], fmt_addr(w["first"]), "-$%04X" % w["last"] if w["last"] != w["first"] else "",
                                         " in bank %d" % w["bank"] if w["bank"] >= 0 else "", w["kinds"]) for w in r["watches"])


def t_branch_new(a):
    r = S.engine.call("branch_new", **{"from": a.get("from")})
    out = "Branch %d created." % r["new_branch"]
    if a.get("select", True):
        r = S.engine.call("branch_select", b=r["new_branch"], frame=r["frame"])
        out += " Selected."
    return out + "\n" + S.where(r)


def t_branch_select(a):
    return S.where(S.engine.call("branch_select", b=a["branch"], frame=a.get("frame")))


def t_branch_set_input(a):
    inputs = a["inputs"]
    if not isinstance(inputs, list):
        inputs = [inputs]
    data = bytes(parse_input(i) for i in inputs) * a.get("repeat", 1)
    if not data:
        raise ToolError("inputs is empty")
    r = S.engine.call("branch_set", b=a.get("branch"), frame=a["frame"], pad=a.get("controller", 1) - 1, data=data.hex())
    return "Set %d frames from frame %d.\n%s" % (r["set"], a["frame"], S.where(r))


def t_branch_splice(a):
    delete, insert = a.get("delete", 0), a.get("insert", 0)
    if delete < 0 or insert < 0 or not (delete or insert):
        raise ToolError("give delete and/or insert, as a number of frames")
    r = S.engine.call("branch_splice", b=a.get("branch"), frame=a["frame"], delete=delete, insert=insert)
    return "Branch was %d frames, now %d: everything from frame %d on moved %s.\n%s" % (
        r["before"], r["length"], a["frame"] + delete,
        "%d frames %s" % (abs(r["length"] - r["before"]), "earlier" if r["length"] < r["before"] else "later") if r["length"] != r["before"] else "nowhere", S.where(r))


def t_branch_list(a):
    r = S.engine.call("branch_list")
    lines = []
    for b in r["branches"]:
        d = b["first_difference"]
        lines.append("%s branch %d: %d frames, %s" % ("*" if b["branch"] == r["branch"] else " ", b["branch"], b["length"],
                                                    "the movie as loaded" if b["branch"] == 0 else ("identical to the movie" if d < 0 else "differs from frame %d" % d)))
    return "\n".join(lines)


def t_branch_delete(a):
    S.engine.call("branch_delete", b=a["branch"])
    return "Branch %d deleted." % a["branch"]


def out_path(given):
    """Where a tool writes the file it was given a path for. In a pnes-studio session that is with the session's
    findings, which the path is relative to, and nowhere else."""
    if not SESSION_DIR:
        return os.path.abspath(os.path.join(ROOT, given))
    base = os.path.normcase(os.path.abspath(FINDINGS_DIR))
    path = os.path.abspath(os.path.join(FINDINGS_DIR, given))
    try:
        inside = os.path.commonpath([base, os.path.normcase(path)]) == base
    except ValueError:  # another drive
        inside = False
    if not inside:
        raise ToolError("this session writes in its own directory only: give a path relative to its findings (%s)" % os.path.abspath(FINDINGS_DIR))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    return path


def t_export_fm2(a):
    path = out_path(a["path"])
    r = S.engine.call("export", b=a.get("branch"), path=path)
    return "Wrote %d frames to %s." % (r["length"], path)


SERIES_ROWS = 1000  # rows of a series that are printed: more is more than is read


def t_series(a):
    exprs = a["exprs"]
    if not isinstance(exprs, list) or not 1 <= len(exprs) <= 16:
        raise ToolError("exprs is a list of 1 to 16 expressions")
    args = {"from": a.get("from"), "to": a["to"], "step": a.get("step", 1), "fast": a.get("fast", False), "live": a.get("live", False)}
    if "from" not in a and not a.get("live"):
        raise ToolError("series needs from")
    for i, e in enumerate(exprs):
        args["expr%d" % i] = S.expr(e)
    r = S.engine.call("series", **args)
    lines = ["frame\t" + "\t".join(exprs)]
    rows = list(zip(*r["values"]))
    last = None
    folded = 0
    cut = 0
    for i, row in enumerate(rows):
        if a.get("changes_only", False) and row == last:
            folded += 1
            continue
        last = row
        if len(lines) > SERIES_ROWS:  # all of it was gone through: what is not shown is said, not cut in silence
            cut += 1
            continue
        lines.append("%d\t%s" % (r["from"] + i * r["step"], "\t".join(str(v) for v in row)))
    if folded:
        lines.append("(%d unchanged rows left out)" % folded)
    if cut:
        lines.append("(%d more rows not shown, the last at frame %d: ask for them with from, or for fewer with step or changes_only)" % (cut, r["from"] + (len(rows) - 1) * r["step"]))
    return "\n".join(lines)


def search_args(a):
    args = {"frame": a.get("frame"), "tail": a.get("tail_frames", 0), "any": a.get("any", False),
            "cond": S.expr(a["cond"]), "max": a.get("max_sequences"), "presses": a.get("max_presses"), "hold": a.get("press_frames"),
            "threads": a.get("threads")}
    segments = a.get("segments")
    if not isinstance(segments, list) or not segments:
        raise ToolError("segments is a non-empty list")
    described = []
    for i, seg in enumerate(segments):
        frames, inputs = expand_segment(seg)
        args["seg%d" % i] = "%d:%s" % (frames, ",".join("%02x" % v for v in inputs))
        described.append("%d frame%s x %d inputs" % (frames, "" if frames == 1 else "s", len(inputs)))
    if a.get("max_presses") or (a.get("press_frames") or 1) > 1:
        hold = a.get("press_frames") or 1
        described.append("%s of %d frame%s, idle otherwise" % (
            ("at most %d press%s" % (a["max_presses"], "" if a["max_presses"] == 1 else "es")) if a.get("max_presses") else "presses", hold, "" if hold == 1 else "s"))
    if "tail_input" in a and a["tail_input"] != "movie":
        args["tail_input"] = parse_input(a["tail_input"])
    if a.get("prune"):
        args["prune"] = S.expr(a["prune"])
    if a.get("maximize") and a.get("minimize"):
        raise ToolError("maximize or minimize, not both")
    if a.get("maximize") or a.get("minimize"):
        args["objective"] = S.expr(a.get("maximize") or a.get("minimize"))
        args["minimize"] = bool(a.get("minimize"))
    if a.get("key"):
        args["key"] = S.expr(a["key"])
    names = []
    for i, v in enumerate(a.get("collect", [])):
        if isinstance(v, str):
            v = {"value": v}
        if not isinstance(v, dict) or "value" not in v:
            raise ToolError("collect entries are expressions or {value, when}")
        args["value%d" % i] = S.expr(v["value"])
        if v.get("when"):
            args["when%d" % i] = S.expr(v["when"])
        names.append(v["value"] + (" when " + v["when"] if v.get("when") else ""))
    return args, names, described


def fmt_duration(sec):
    if sec < 0:
        return "unknown"
    if sec < 120:
        return "%.1f s" % sec
    if sec < 7200:
        return "%.0f minutes" % (sec / 60)
    if sec < 172800:
        return "%.1f hours" % (sec / 3600)
    if sec < 86400 * 730:
        return "%.0f days" % (sec / 86400)
    return "%.3g years" % (sec / (86400 * 365.25))


def t_search_estimate(a):
    args, _, described = search_args(a)
    r = S.engine.call("search_estimate", **args)
    S.search = None
    head = "%s\n%d sequences on %d threads." % ("; ".join(described), r["sequences"], r["threads"])
    if r["finished"]:
        return head + " It fits in the sample: all of it ran in %.2f s (%d hits). search_start runs it for the results." % (r["sample_seconds"], r["sample_hits"])
    return head + (" Measured: the first %d ran in %.2f s (%d frames emulated, %d hits), %.0f sequences/s, so about %s for all of it."
                   " Every thread sampled the start of its own share; pruning and early hits elsewhere can make it shorter or longer.") % (
        r["sampled"], r["sample_seconds"], r["sample_frames"], r["sample_hits"], r["sequences_per_second"], fmt_duration(r["seconds"]))


def t_search_start(a):
    args, names, described = search_args(a)
    r = S.engine.call("search_start", **args)
    S.search = {"values": names, "objective": a.get("maximize") or a.get("minimize")}
    return "Started from frame %d: %s = %d sequences on %d threads. Poll search_status, then search_results." % (
        r["start_frame"], "; ".join(described), r["sequences"], r["threads"])


def fmt_search_status(r):
    pct = 100.0 * r["done"] / r["sequences"] if r["sequences"] else 100.0
    rate = r["done"] / r["seconds"] if r["seconds"] > 0 else 0
    state = "running" if r["running"] else ("stopped early" if r["stopped_early"] else "finished")
    eta = ""
    if r["running"] and rate > 0:
        eta = ", about %.0f s left" % ((r["sequences"] - r["done"]) / rate)
    return "%s: %d of %d sequences (%.1f%%), %d hits, %d frames in %.2f s on %d threads%s" % (
        state, r["done"], r["sequences"], pct, r["hits"], r["emulated"], r["seconds"], r["threads"], eta)


def t_search_status(a):
    return fmt_search_status(S.engine.call("search_status", wait_ms=int(a.get("wait_seconds", 0) * 1000)))


def t_search_cancel(a):
    return fmt_search_status(S.engine.call("search_cancel"))


def t_search_results(a):
    r = S.engine.call("search_results", n=a.get("n", 20), verify=a.get("verify", True))
    info = S.search or {"values": [], "objective": None}
    lines = [fmt_search_status(r),
             "%d distinct outcomes kept (at most 1024), showing %d. Start frame %d on branch %d." % (r["distinct"], len(r["results"]), r["start_frame"], r["of_branch"])]
    for h in r["results"]:
        inputs = [show_input(b) for b in bytes.fromhex(h["inputs"])]
        line = "#%d: hit at frame %d, %d presses" % (h["index"], h["hit_frame"], h["presses"])
        if "objective" in h:
            line += ", %s = %d" % (info["objective"] or "objective", h["objective"])
        for name, v in zip(info["values"] or ["value%d" % i for i in range(len(h["values"]))], h["values"]):
            line += ", %s = %d" % (name, v)
        if "verified" in h:
            if h["verified"]:
                line += "  [verified on the interpreter]"
            else:
                i = h["interpreter"]
                line += "  [NOT confirmed by the interpreter: condition %s, values %s, objective %d]" % (
                    "holds" if i["condition"] else "does not hold", i["values"], i["objective"])
        lines.append(line)
        lines.append("     " + " ".join(inputs))
    if r["differ"]:
        lines.append("%d results differ on the interpreter: the engines should agree, so this is a JIT bug: trust the interpreter." % r["differ"])
    lines.append("search_apply(index) puts a result in a new branch.")
    lines.append(S.where(r))
    return "\n".join(lines)


def t_search_apply(a):
    r = S.engine.call("search_apply", index=a.get("index", 0))
    out = "Branch %d holds the result (inputs from frame %d, hit at frame %d)." % (r["new_branch"], r["start_frame"], r["hit_frame"])
    if a.get("select", True):
        r2 = S.engine.call("branch_select", b=r["new_branch"], frame=r["hit_frame"])
        out += " Selected.\n" + S.where(r2)
    return out


def t_screenshot(a):
    fd, path = tempfile.mkstemp(suffix=".rgba")
    os.close(fd)
    try:
        r = S.engine.call("screenshot", frame=a.get("frame"), path=path)
        with open(path, "rb") as f:
            raw = f.read()
    finally:
        os.unlink(path)
    scale = a.get("scale", 2)
    if scale not in (1, 2, 3, 4):
        raise ToolError("scale is 1 to 4")
    png = png_from_rgba(raw, r["width"], r["height"], scale)
    text = "The screen at the start of frame %d (drawn by frame %d)." % (r["of_frame"], max(r["of_frame"] - 1, 0))
    if a.get("path"):
        out = out_path(a["path"])
        with open(out, "wb") as f:
            f.write(png)
        text += " Saved to %s." % out
    return [{"type": "text", "text": text}, {"type": "image", "data": base64.b64encode(png).decode(), "mimeType": "image/png"}]


def t_label_set(a):
    name = a["name"]
    if not re.fullmatch(r"[A-Za-z_]\w*", name) or name.lower() in KEYWORDS:
        raise ToolError("a label is a name like player_x and not a word of the expression language")
    S.dir()
    if a.get("delete"):
        if S.labels.pop(name, None) is None:
            raise ToolError("no such label")
        S.save_labels()
        return "Deleted %s." % name
    if "addr" not in a:
        raise ToolError("addr is required")
    S.labels[name] = {"addr": S.addr(a["addr"]), "note": a.get("note", "")}
    S.save_labels()
    return "%s = $%04X. Usable in expressions (ram[%s]) and as an address." % (name, S.labels[name]["addr"], name)


def t_label_list(a):
    S.dir()
    if not S.labels:
        return "No labels for this ROM."
    return "\n".join("$%04X %s%s" % (i["addr"], n, "  ; " + i["note"] if i.get("note") else "")
                     for n, i in sorted(S.labels.items(), key=lambda kv: (kv[1]["addr"], kv[0])))


def t_note_add(a):
    text = a["text"].strip()
    if not text:
        raise ToolError("text is empty")
    with open(os.path.join(S.dir(), "notes.jsonl"), "a") as f:
        f.write(json.dumps({"time": time.strftime("%Y-%m-%d %H:%M"), "frame": a.get("frame"), "text": text}) + "\n")
    return "Noted."


def t_note_list(a):
    try:
        with open(os.path.join(S.dir(), "notes.jsonl")) as f:
            notes = [json.loads(l) for l in f if l.strip()]
    except OSError:
        notes = []
    if a.get("contains"):
        notes = [n for n in notes if a["contains"].lower() in n["text"].lower()]
    if not notes:
        return "No notes."
    return "\n".join("[%s%s] %s" % (n["time"], ", frame %d" % n["frame"] if n.get("frame") is not None else "", n["text"]) for n in notes[-a.get("n", 50):])


def t_poke(a):
    r = S.engine.call("poke", addr=S.addr(a["addr"]), value=parse_input(a["value"]) if isinstance(a["value"], str) else a["value"])
    return ("Poked. This state is not something the movie produces: it is for experiments only, is never saved in a branch or an export, "
            "and is dropped by the next seek.\n" + S.where(r))


def t_coverage(a):
    r = S.engine.call("coverage", **{"from": a["from"], "to": a["to"], "base_from": a.get("base_from"), "base_to": a.get("base_to"), "base_branch": a.get("base_branch")})
    diff = a.get("base_from") is not None
    head = "%d instructions executed in frames %d-%d of branch %d" % (r["executed"], a["from"], a["to"] - 1, r["branch"])
    if diff:
        head += "; %d of them never executed in the base range, in %d places:" % (r["instructions"], r["num_ranges"])
        if not r["instructions"]:
            return head.replace(", in 0 places:", ".")
    else:
        head += ", in %d runs of code:" % r["num_ranges"]
    lines = [head]
    for first, last, n, bank in r["ranges"]:
        name = S.name_of(first)
        lines.append("  %s$%04X-$%04X  %3d instructions%s" % ("bank %2d  " % bank if S.banked and bank >= 0 else ("         " if S.banked else ""), first, last, n, "  ; " + name if name else ""))
    if r["num_ranges"] > len(r["ranges"]):
        lines.append("  ... and %d more" % (r["num_ranges"] - len(r["ranges"])))
    return "\n".join(lines)


def beam_inputs(a):
    seg = {k: a[k] for k in ("buttons", "always", "exclude", "inputs") if k in a}
    if "buttons" not in seg and "inputs" not in seg:
        raise ToolError("give buttons or inputs")
    _, inputs = expand_segment(seg)
    if len(inputs) > 64:
        raise ToolError("at most 64 different inputs per frame (%d given)" % len(inputs))
    return inputs


def ignore_ranges(items):
    """["$0A-$0C", "$6FC", 0x200] -> "a-c,6fc,200" for the engine."""
    if not items:
        return None
    out = []
    for item in items if isinstance(items, list) else [items]:
        parts = [p.strip() for p in str(item).split("-")] if not isinstance(item, int) else [item]
        if not 1 <= len(parts) <= 2:
            raise ToolError("ignore takes addresses or ranges like \"$200-$3FF\"")
        out.append("-".join("%x" % S.addr(p) for p in parts))
    return ",".join(out)


def t_beam_search(a):
    if a.get("maximize") and a.get("minimize"):
        raise ToolError("maximize or minimize, not both")
    objective = a.get("maximize") or a.get("minimize")
    inputs = beam_inputs(a)
    also = a.get("also", [])
    if len(also) > 8 or not all(isinstance(o, dict) and len(o) == 1 and next(iter(o)) in ("maximize", "minimize") for o in also):
        raise ToolError("also is up to 8 more objectives, each {maximize: expression} or {minimize: expression}")
    if also and not objective:
        raise ToolError("also adds objectives to the first: give maximize or minimize too")
    more = {}
    for i, o in enumerate(also):
        more["objective%d" % (i + 1)] = S.expr(next(iter(o.values())))
        more["minimize%d" % (i + 1)] = "minimize" in o
    if a.get("live") and "frame" in a:
        raise ToolError("live starts where the session is: no frame")
    r = S.engine.call("beam", frame=a.get("frame"), depth=a.get("max_frames", 60), width=a.get("width", 512), results=a.get("results"), live=a.get("live", False),
                      inputs=",".join("%02x" % v for v in inputs), cond=S.expr(a["cond"]) if a.get("cond") else None,
                      objective=S.expr(objective) if objective else None, minimize=bool(a.get("minimize")),
                      prune=S.expr(a["prune"]) if a.get("prune") else None, key=S.expr(a["key"]) if a.get("key") else None, bucket=S.expr(a["bucket"]) if a.get("bucket") else None,
                      ignore=ignore_ranges(a.get("ignore")),
                      budget=a.get("max_emulated_frames"), threads=a.get("threads"), seconds=a.get("max_seconds"),
                      keep_ref=a.get("keep_movie_path"), **more)
    lines = ["From frame %d%s with %d inputs per frame: %d frames deep, %d frames emulated on %d threads, at most %d states alive." % (
        r["start_frame"], " (the live state, as it was)" if r.get("live") else "", len(inputs), r["levels"], r["emulated"], r["threads"], r["max_states"])]
    early = " before the frame budget ran out" if r["out_of_budget"] else (" before the time ran out (max_seconds)" if r["out_of_time"] else "")
    if a.get("cond"):
        if r["found"]:
            lines.append("The condition first holds after %d frames (frame %d).%s" % (
                r["levels"], r["start_frame"] + r["levels"],
                " States were dropped along the way (width), so an earlier hit is not ruled out." if r["truncated"] else
                " No state was dropped: with these inputs nothing reaches it earlier."))
        else:
            lines.append("The condition never held%s." % (early if early else
                                                          (" (states were dropped: not exhaustive)" if r["truncated"] else " within the depth: with these inputs it is unreachable")))
    elif early:
        lines.append("Stopped early%s: these are the best states %d frames in." % (early.replace(" before", ","), r["levels"]))
    ref = r.get("ref")
    if ref:
        if ref["alive"]:
            lines.append("The branch's own path stayed in the search throughout; its worst rank was %d (frame %d)%s." % (
                ref["worst_rank"] + 1, r["start_frame"] + ref["worst_level"] + 1,
                ", kept past the width %d times" % ref["rescued"] if ref["rescued"] else ""))
        elif ref["lost_rank"] < 0:
            lines.append("The branch's own path left the search at frame %d: no candidate matched it (these inputs cannot follow it, or prune took it)." % (
                r["start_frame"] + ref["lost_level"] + 1))
        else:
            lines.append("The branch's own path was dropped at frame %d: rank %d, objective %d, the last kept had %d." % (
                r["start_frame"] + ref["lost_level"] + 1, ref["lost_rank"] + 1, ref["lost_objective"], ref["cutoff_objective"]))
    for h in r["results"]:
        line = "#%d: %d frames" % (h["index"], h["frames"])
        if objective:
            line += ", %s = %d" % (objective, h["objective"])
        for o, v in zip(also, h.get("extras", [])):
            line += ", %s = %d" % (next(iter(o.values())), v)
        line += "  [verified on the interpreter]" if h["verified"] else "  [NOT confirmed by the interpreter (objective there: %d)]" % h["interpreter_objective"]
        lines.append(line)
        lines.append("     " + fold_inputs(bytes.fromhex(h["inputs"])))
    if r["results"]:
        lines.append("beam_apply(index) puts a result in a new branch." + (
            " The branch does not have the live state the search started from: its inputs only do this from that state." if r.get("live") else ""))
    return "\n".join(lines)


def fold_inputs(data):
    runs = []
    i = 0
    while i < len(data):
        j = i
        while j + 1 < len(data) and data[j + 1] == data[i]:
            j += 1
        runs.append("%s%s" % (show_input(data[i]), " x%d" % (j - i + 1) if j > i else ""))
        i = j + 1
    return ", ".join(runs)


def ram_ranges(items, name):
    """Addresses and ranges of RAM ("$0747", a label, "$07F8-$07FA") as the engine takes them: hex first-last, comma separated."""
    if items is None:
        return None
    if not isinstance(items, list):
        raise ToolError("%s is a list of RAM addresses and ranges, such as [\"$0747\", \"$07F8-$07FA\"]" % name)
    out = []
    for item in items:
        try:
            lo = hi = S.addr(item)
        except ToolError:
            parts = str(item).split("-")
            if len(parts) != 2:
                raise
            lo, hi = S.addr(parts[0]), S.addr(parts[1])
        if not 0 <= lo <= hi < 0x800:
            raise ToolError("%s: %s is not RAM ($0000-$07FF), or its end is before its start" % (name, item))
        out.append("%x-%x" % (lo, hi))
    return ",".join(out) if out else None


def fmt_ranges(addrs):
    """Sorted addresses as a list ready to be given back: ["$0747", "$07F8-$07FA"]."""
    out = []
    addrs = sorted(addrs)
    i = 0
    while i < len(addrs):
        j = i
        while j + 1 < len(addrs) and addrs[j + 1] == addrs[j] + 1:
            j += 1
        out.append('"$%04X"' % addrs[i] if j == i else '"$%04X-$%04X"' % (addrs[i], addrs[j]))
        i = j + 1
    return "[" + ", ".join(out) + "]"


GLITCH_ROWS = 40     # addresses listed with all that is known of them
GLITCH_COMMON = 0.25  # an address that is odd in more of the trials than this says little
GLITCH_REPLAY_ROWS = 20  # results of the interpreter that are listed: those that run the most new code


def t_glitch_hunt(a):
    inputs = beam_inputs(a)
    if a.get("maximize") and a.get("minimize"):
        raise ToolError("maximize or minimize, not both")
    if (a.get("maximize") or a.get("minimize")) and not a.get("keep"):
        raise ToolError("maximize and minimize order the trials that keep holds in: give keep")
    # Every run has trials of its own: a seed no other run is likely to have had, unless one is asked for again.
    seed = a["seed"] if a.get("seed") is not None else random.getrandbits(61)
    objective = a.get("maximize") or a.get("minimize")
    r = S.engine.call("glitch", frame=a.get("frame"), frames=a.get("trial_frames", 120), trials=a.get("trials"), hold=a.get("max_hold", 8),
                      seed=seed, inputs=",".join("%02x" % v for v in inputs), base_from=a.get("base_from"), base_to=a.get("base_to"),
                      prune=S.expr(a["prune"]) if a.get("prune") else None, keep=S.expr(a["keep"]) if a.get("keep") else None,
                      objective=S.expr(objective) if objective else None, minimize=1 if a.get("minimize") else None,
                      ignore=ram_ranges(a.get("ignore"), "ignore"), watch=ram_ranges(a.get("watch"), "watch"),
                      seconds=a.get("max_seconds"), threads=a.get("threads"))
    start = r["start_frame"]
    at = lambda frame: "frame %d (%d in)" % (frame, frame - start)
    vals = lambda x, n: ",".join("$%02X" % v for v in x) + (" ..." if n > len(x) else "")
    lines = ["%d random trials of %d frames from frame %d (%d inputs, %d frames emulated). Normal = frames %d-%d of branch %d." % (
        r["trials"], r["trial_frames"], start, len(inputs), r["emulated"], r["base_from"], r["base_to"] - 1, r["branch"]),
        "%.1f s on %d threads, %s frames/s. Seed %d.%s%s" % (r["seconds"], r["threads"], "{:,.0f}".format(r["emulated"] / r["seconds"]) if r["seconds"] > 0 else "?", seed,
            " %d trials had the inputs of an earlier one and were not run again." % r["skipped"] if r["skipped"] else "",
            " It stopped early: every input sequence these inputs, max_hold and trial_frames can make has been tried, so more time finds nothing more." if r["exhausted"] else ""),
        "%d trials did something the baseline never does." % r["odd_trials"]]

    if a.get("keep"):
        if not r["kept_of"]:
            lines.append("keep never held, in any trial.")
        else:
            lines.append("keep held in %d trials%s: results #%d-#%d, %s. Each is cut at the frame keep first held." % (
                r["kept_of"], "" if r["kept"] == r["kept_of"] else ", of which the best %d are kept" % r["kept"], r["hits"][0]["index"], r["hits"][0]["index"] + r["kept"] - 1,
                ("the %s %s first" % ("smallest" if a.get("minimize") else "largest", objective)) if objective else "the earliest first"))
            for h in r["hits"][:12]:
                lines.append("  #%d  %s%s%s" % (h["index"], at(h["frame"]), "  %s = %d" % (objective, h["objective"]) if objective else "",
                                             "  (%d odd RAM addresses on the way)" % h["odd"] if h["odd"] else ""))
            if r["kept"] > 12:
                lines.append("  ... and %d more, in that order." % (r["kept"] - 12))

    names = {"j": "THE CPU JAMS (it runs into a byte that is no instruction)", "d": "the stack goes deeper than ever", "h": "the stack is emptier than ever (more was pulled than pushed)"}
    for f in r["flags"]:
        lines.append("%s: in %d trials, first reached by #%d at %s." % (names[f["what"]], f["trials"], f["index"], at(f["frame"])))
    if r["pcs"]:
        lines.append("A frame ends at a place none does in the baseline: %d places, the rarest first:" % r["num_pcs"])
        for p in r["pcs"][:12]:
            lines.append("  $%04X  in %d trials  #%d at %s" % (p["pc"], p["trials"], p["index"], at(p["frame"])))
        if r["num_pcs"] > 12:
            lines.append("  ... and %d more." % (r["num_pcs"] - 12))

    ran = max(1, r["ran"])
    rare = [x for x in r["addrs"] if x["trials"] <= ran * GLITCH_COMMON]
    common = [x for x in r["addrs"] if x["trials"] > ran * GLITCH_COMMON]
    if r["addrs"]:
        lines.append("RAM addresses with values never seen there: %d, the rarest first. Each with the trial that got there in the fewest frames:" % r["num_addrs"])
    for x in rare[:GLITCH_ROWS]:
        normal = ("normally %s" % vals(x["normal"], x["num_normal"])) if x["states"] else "(normal $%02X-$%02X)" % (x["lo"], x["hi"])
        lines.append("  %s  took %s  %s  in %d trials  #%d =$%02X at %s" % (
            fmt_addr(x["addr"]), vals(x["values"], x["num_values"]), normal, x["trials"], x["index"], x["value"], at(x["frame"])))
    if len(rare) > GLITCH_ROWS:
        lines.append("  ... and %d more that are as rare or less: %s" % (len(rare) - GLITCH_ROWS, fmt_ranges(x["addr"] for x in rare[GLITCH_ROWS:])))
    if common:
        lines.append("In more than a quarter of the trials, so they say little (timers, counters, what any other input changes):")
        for x in common[:12]:
            normal = ("normally %s" % vals(x["normal"], x["num_normal"])) if x["states"] else "(normal $%02X-$%02X)" % (x["lo"], x["hi"])
            lines.append("  %s  took %s  %s  in %d trials" % (fmt_addr(x["addr"]), vals(x["values"], x["num_values"]), normal, x["trials"]))
        lines.append("  Look at what they are (ram, label_set), and leave out the ones that are noise: ignore=%s" % fmt_ranges(x["addr"] for x in common))

    told = {"k": "kept", "j": "jam", "d": "deep stack", "h": "empty stack", "p": "frame ends at $%04X", "a": "%s=$%02X"}
    shown = 0
    for c in sorted(r["replays"], key=lambda c: (-c["ram_exec"], -c["new_code"], c["index"])):
        if not c["new_code"] and c["confirmed"]:
            continue
        what = told[c["what"]] % ((c["at"],) if c["what"] == "p" else (fmt_addr(c["at"]), c["value"]) if c["what"] == "a" else ())
        if not shown:
            lines.append("Of the %d results gone through on the interpreter:" % r["replayed"])
        shown += 1
        found = []
        if c["ram_exec"]:
            found.append("EXECUTES %d INSTRUCTIONS OUTSIDE ROM" % c["ram_exec"])
        if c["new_code"]:
            found.append("%d instructions of new code (first at $%04X%s)" % (c["new_code"], c["first_new"], fmt_bank(c.get("first_new_bank"))))
        if not c["confirmed"]:
            found.append("JIT only: NOT confirmed by the interpreter")
        if shown <= GLITCH_REPLAY_ROWS:
            lines.append("  #%d (%s): %s" % (c["index"], what, "; ".join(found)))
    if shown > GLITCH_REPLAY_ROWS:
        lines.append("  ... and %d more that run less new code." % (shown - GLITCH_REPLAY_ROWS))
    if r["replayed"] and not shown:
        lines.append("The %d results gone through on the interpreter are all confirmed there, and none runs code the baseline never runs." % r["replayed"])

    # Whether more of the same is worth its time: by when the last new thing first showed.
    if not r["results"]:
        lines.append("Nothing unusual.")
    if r["exhausted"]:
        pass
    elif a.get("keep") and not r["kept_of"]:
        lines.append("With no trial that keep held in, random input from here may not get there at all: check the condition against a state where it holds, or start closer to it.")
    elif r["trials"] >= 200 and r["last_new"] >= 0:
        part = (r["last_new"] + 1) / r["trials"]
        if part > 0.8:
            lines.append("New things were still turning up at the end (the last at trial %d of %d): a longer max_seconds is likely to find more." % (r["last_new"] + 1, r["trials"]))
        elif part < 0.35:
            lines.append("Nothing new after trial %d of %d: more time on the same trials is unlikely to find more. Another frame, other inputs, max_hold or trial_frames will." % (r["last_new"] + 1, r["trials"]))
    elif r["trials"] >= 200:
        lines.append("Nothing odd in any of them: more time on the same trials is unlikely to change that. Another frame, other inputs, max_hold or trial_frames may.")
    if r["results"]:
        lines.append("glitch_apply(index) puts a result (#) in a new branch, its inputs only as far as the frame given; then coverage / series / watch_add to see what it does. "
                     "To go after one of these: keep=\"ram[$addr] == value\", or watch=[the addresses that matter].")
    return "\n".join(lines)


def t_glitch_apply(a):
    r = S.engine.call("glitch_apply", index=a.get("index", 0))
    out = "Branch %d holds result #%d: the trial's inputs from frame %d to %d, then what the branch had.\n%s" % (
        r["new_branch"], a.get("index", 0), r["start_frame"], r["hit_frame"] - 1, fold_inputs(bytes.fromhex(r["inputs"])))
    if a.get("select", True):
        out += "\nSelected.\n" + S.where(S.engine.call("branch_select", b=r["new_branch"], frame=r["hit_frame"]))
    return out


def t_beam_apply(a):
    r = S.engine.call("beam_apply", index=a.get("index", 0))
    out = "Branch %d holds the result (inputs from frame %d to %d)." % (r["new_branch"], r["start_frame"], r["hit_frame"] - 1)
    if a.get("select", True):
        out += " Selected.\n" + S.where(S.engine.call("branch_select", b=r["new_branch"], frame=r["hit_frame"]))
    return out


def t_scan(a):
    if bool(a.get("maximize")) == bool(a.get("minimize")):
        raise ToolError("give maximize or minimize")
    metric = a.get("maximize") or a.get("minimize")
    sign = 1 if a.get("maximize") else -1
    first, last, step = a["from"], a["to"], a.get("step", 1)
    if step < 1 or last < first or (last - first) // step >= 200000:
        raise ToolError("from <= to, step >= 1, at most 200000 start frames")
    args, _, described = search_args({"segments": a["segments"], "cond": "1", "tail_frames": a.get("tail_frames", 0),
                                      "max_presses": a.get("max_presses"), "press_frames": a.get("press_frames"),
                                      ("maximize" if sign > 0 else "minimize"): metric})
    depth = sum(expand_segment(s)[0] for s in a["segments"]) + a.get("tail_frames", 0)
    status = S.engine.call("status")
    base = S.engine.call("series", **{"from": first + depth, "to": last + depth, "step": step, "expr0": S.expr(metric)})["values"][0]
    deadline = time.time() + a.get("time_limit", 120)
    found = []
    unconfirmed = 0
    frame = first
    done = 0
    last_flush = time.time()
    for i, frame in enumerate(range(first, last + 1, step)):
        if time.time() > deadline:
            break
        args["frame"] = frame
        S.engine.call("search_start", **args)
        while S.engine.call("search_status", wait_ms=60000)["running"]:
            pass
        res = S.engine.call("search_results", n=1, verify=1)["results"]
        done = i + 1
        now_t = time.time()
        if now_t - last_flush >= 0.5:
            S.read_stats()
            S.write_stats(active_tool="scan", active_since=deadline - a.get("time_limit", 120))
            last_flush = now_t
        if not res or (res[0]["objective"] - base[i]) * sign <= 0:
            continue
        if not res[0]["verified"]:
            unconfirmed += 1
            continue
        found.append((frame, base[i], res[0]["objective"], res[0]["inputs"]))
    S.search = None
    S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
    lines = ["Tried %s at %d start frames (%d-%d), comparing %s %d frames later with what branch %d does." % (
        "; ".join(described), done, first, first + (done - 1) * step if done else first, metric, depth, status["branch"])]
    if done < len(base):
        lines.append("Out of time: continue with from=%d." % (first + done * step))
    if not found:
        lines.append("Nothing beats the branch.")
    for frame, was, now, inputs in found:
        lines.append("  frame %d: %d -> %d  with %s" % (frame, was, now, " ".join(show_input(b) for b in bytes.fromhex(inputs))))
    if unconfirmed:
        lines.append("%d apparent improvements were JIT artifacts (not confirmed by the interpreter) and are left out." % unconfirmed)
    return "\n".join(lines)


def t_milestones(a):
    marks = a["marks"]
    if not isinstance(marks, list) or not marks or not all(isinstance(m, dict) and "name" in m and "expr" in m for m in marks):
        raise ToolError("marks is a list of {name, expr}")
    status = S.engine.call("status")
    branches = a.get("branches", sorted({0, status["branch"]}))
    table = {}
    for b in branches:
        frame = a.get("from", 0)
        r = S.engine.call("branch_select", b=b, frame=frame)
        row = []
        for m in marks:
            if frame is None:
                row.append(None)
                continue
            r = S.engine.call("until", expr=S.expr(m["expr"]), limit=max(1, min(1000000, r["frames"] + 600 - r["frame"])), fast=a.get("fast", False))
            frame = r["frame"] if r["found"] else None
            row.append(frame)
        table[b] = row
    S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
    ref = table[branches[0]]
    lines = ["milestone\t" + "\t".join("branch %d" % b for b in branches)]
    for i, m in enumerate(marks):
        cells = []
        for b in branches:
            v = table[b][i]
            if v is None:
                cells.append("never")
            elif b == branches[0] or ref[i] is None:
                cells.append(str(v))
            else:
                cells.append("%d (%+d)" % (v, v - ref[i]))
        lines.append("%s\t%s" % (m["name"], "\t".join(cells)))
    lines.append("Frames are where each expression first holds, looking for them in order.")
    return "\n".join(lines)


INPUTS_CHUNK = 100000  # what the engine gives in one reply


def read_inputs(branch, start, n):
    """Controller 1, controller 2 and the commands of n frames of a branch, as bytes. Past its end they are zero."""
    out = (bytearray(), bytearray(), bytearray())
    while n > 0:
        take = min(n, INPUTS_CHUNK)
        r = S.engine.call("inputs", **{"from": start, "n": take, "branch": branch})
        for buf, key in zip(out, ("pad1", "pad2", "cmd")):
            buf += bytes.fromhex(r[key])
        start += take
        n -= take
    return tuple(bytes(b) for b in out)


def branch_length(branch):
    return S.engine.call("inputs", **{"from": 0, "n": 1, "branch": branch})["length"]


def write_inputs(branch, frame, data, pad=0):
    for off in range(0, len(data), INPUTS_CHUNK):
        S.engine.call("branch_set", b=branch, frame=frame + off, pad=pad, data=data[off:off + INPUTS_CHUNK].hex())


def marks_of(a):
    """The conditions a tool waits for, in order: marks, or cond alone. -> [(name, expression)]"""
    if ("cond" in a) == ("marks" in a):
        raise ToolError("give cond, or marks: [{name, expr}, ...] in the order they happen")
    if "cond" in a:
        return [("cond", S.expr(a["cond"]))]
    marks = a["marks"]
    if not marks or not all(isinstance(m, dict) and "name" in m and "expr" in m for m in marks):
        raise ToolError("marks is a list of {name, expr}")
    return [(str(m["name"]), S.expr(m["expr"])) for m in marks]


def run_marks(marks, limit, fail=None, fast=False):
    """From where the session is, each mark in order, each within limit frames of the one before.
    -> (the frame of each, None from the first that never held; the frame at which fail held, or None)"""
    frames = []
    for _, expr in marks:
        r = S.engine.call("until", expr=expr, limit=limit, fail=fail, fast=fast)
        if not r["found"]:
            return frames + [None] * (len(marks) - len(frames)), r["frame"] if r.get("failed") else None
        frames.append(r["frame"])
    return frames, None


def eval_exprs(exprs):
    out = []
    for i in range(0, len(exprs), 8):
        out += S.engine.call("eval", **{"expr%d" % k: S.expr(e) for k, e in enumerate(exprs[i:i + 8])})["values"]
    return out


def poke_list(item):
    """{"$51B": 18, "lives": "$05"} -> [(addr, value)]"""
    if not isinstance(item, dict) or not item:
        raise ToolError("a poke is an object of address: byte")
    out = []
    for key, value in item.items():
        value = parse_input(value) if isinstance(value, str) else value
        if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 255:
            raise ToolError("poke %s: the value must be a byte" % key)
        out.append((S.addr(key), value))
    return out


def run_variants(base, frame, variants, marks, limit, fail, report, fast, max_seconds, keep=False):
    """Each variant is tried on a copy of the base branch: (label, delay, delay_input, inputs, pokes). -> rows, kept
    A row: (label, frames per mark, the frame fail held at, the report values, whether it was tried)."""
    status = S.engine.call("status")
    work = S.engine.call("branch_new", **{"from": base})["new_branch"]
    deadline = time.time() + max_seconds
    rows = []
    kept = None
    last_flush = time.time()

    def apply(v):
        _, delay, delay_input, inputs, _ = v
        undo = []
        if delay:
            S.engine.call("branch_splice", b=work, frame=frame, insert=delay)
            undo.append(lambda: S.engine.call("branch_splice", b=work, frame=frame, delete=delay))
            if delay_input:
                write_inputs(work, frame, bytes([delay_input]) * delay)
        if inputs:
            was = read_inputs(work, frame + delay, len(inputs))[0]
            write_inputs(work, frame + delay, bytes(inputs))
            undo.append(lambda: write_inputs(work, frame + delay, was))
        return undo

    try:
        for v in variants:
            if time.time() > deadline:
                rows.append((v[0], [None] * len(marks), None, [], False))
                continue
            undo = apply(v)
            S.engine.call("branch_select", b=work, frame=frame)
            for addr, value in v[4] or ():
                S.engine.call("poke", addr=addr, value=value)
            frames, failed = run_marks(marks, limit, fail, fast)
            values = eval_exprs(report) if report else []
            rows.append((v[0], frames, failed, values, True))
            for fn in reversed(undo):
                fn()
            if time.time() - last_flush >= 0.5:
                S.read_stats()
                S.write_stats(active_tool="variants", active_since=deadline - max_seconds)
                last_flush = time.time()
        done = [i for i, r in enumerate(rows) if r[4] and r[1][-1] is not None]
        if keep and done:
            best = min(done, key=lambda i: (rows[i][1][-1], i))
            if variants[best][4]:
                kept = (best, None)  # a poked state is not something a branch has
            else:
                apply(variants[best])
                kept = (best, work)
    finally:
        S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
        if not (kept and kept[1] is not None):
            S.engine.call("branch_delete", b=work)
    return rows, kept


def fmt_variants(rows, marks, report, kept, what):
    base = rows[0][1] if rows and rows[0][4] else None
    tried = [r for r in rows if r[4]]
    done = [r for r in tried if r[1][-1] is not None]
    best = min((r[1][-1] for r in done), default=None)
    lines = ["%s\t%s%s\tresult" % (what, "\t".join(n for n, _ in marks), "".join("\t" + e for e in report))]
    for label, frames, failed, values, was_tried in rows:
        if not was_tried:
            continue
        cells = []
        for i, f in enumerate(frames):
            if f is None:
                cells.append("never")
            elif base and base[i] is not None and frames is not base:
                cells.append("%d (%+d)" % (f, f - base[i]))
            else:
                cells.append(str(f))
        if frames[-1] is not None:
            result = "ok" + (" *best" if frames[-1] == best else "")
        elif failed is not None:
            result = "FAILED at frame %d (the fail condition)" % failed
        else:
            result = "never reached %s" % marks[sum(f is not None for f in frames)][0]
        lines.append("%s\t%s%s\t%s" % (label, "\t".join(cells), "".join("\t%d" % v for v in values), result))
    lines.append("%d of %d reach the end%s." % (len(done), len(tried), "" if len(tried) == len(rows) else
                                                " (out of time: %d were not tried, raise max_seconds)" % (len(rows) - len(tried))))
    if kept:
        lines.append("The best (%s) %s." % (rows[kept[0]][0], "is branch %d" % kept[1] if kept[1] is not None else
                                            "starts from a poked state, which no branch has: nothing was kept"))
    return "\n".join(lines)


def t_variants(a):
    status = S.engine.call("status")
    base = a.get("branch", status["branch"])
    frame = a["frame"]
    marks = marks_of(a)
    delays = a.get("delay", [0])
    delays = list(range(delays + 1)) if isinstance(delays, int) else delays
    if not delays or not all(isinstance(d, int) and not isinstance(d, bool) and 0 <= d <= 100000 for d in delays):
        raise ToolError("delay is a number of frames (0 to that many are tried) or a list of them")
    delay_input = parse_input(a.get("delay_input", ""))
    alts = a.get("inputs") or [None]
    if not all(alt is None or (isinstance(alt, list) and alt) for alt in alts):
        raise ToolError("inputs is a list of alternatives, each a list of inputs: [[\"R\",\"RA\"],[\"RA\",\"R\"]]")
    alts = [None if alt is None else [parse_input(i) for i in alt] for alt in alts]
    pokes = [None if p is None else poke_list(p) for p in (a.get("pokes") or [None])]
    variants = [("(unchanged)", 0, 0, None, None)]
    for d in delays:
        for alt in alts:
            for poke in pokes:
                if not (d or alt or poke):
                    continue
                parts = (["wait %d" % d] if d else []) + (["inputs " + " ".join(show_input(i) for i in alt)] if alt else []) + (
                    ["poke " + " ".join("$%04X=$%02X" % p for p in poke)] if poke else [])
                variants.append((", ".join(parts), d, delay_input, alt, poke))
    if len(variants) > 100000:
        raise ToolError("%d variants: at most 100000" % len(variants))
    report = a.get("report", [])
    rows, kept = run_variants(base, frame, variants, marks, a.get("limit", 3600), S.expr(a["fail"]) if a.get("fail") else None,
                              report, a.get("fast", False), a.get("max_seconds", 120), a.get("keep_best", False))
    return ("Branch %d changed at frame %d, %d variants; frames are where each condition first holds, with the difference to the unchanged branch.\n" % (
        base, frame, len(variants) - 1)) + fmt_variants(rows, marks, report, kept, "variant")


def addr_list(items):
    """["$51A-$522", "lives"] -> [addresses]"""
    out = []
    for item in items if isinstance(items, list) else [items]:
        parts = [p.strip() for p in str(item).split("-")] if not isinstance(item, int) else [item]
        if not 1 <= len(parts) <= 2:
            raise ToolError("addresses or ranges like \"$51A-$522\"")
        lo, hi = S.addr(parts[0]), S.addr(parts[-1])
        if hi < lo:
            raise ToolError("the range %s is backwards" % item)
        out += range(lo, hi + 1)
    return out


def t_seed_survey(a):
    status = S.engine.call("status")
    base = a.get("branch", status["branch"])
    frame = a["frame"]
    marks = marks_of(a)
    addrs = addr_list(a["rng"])
    if not 1 <= len(addrs) <= 64:
        raise ToolError("rng is 1 to 64 bytes")
    given = [k for k in ("advance", "values", "random") if k in a]
    if len(given) != 1:
        raise ToolError("give exactly one of advance, values, random")
    seeds = []
    if "advance" in a:
        n = a["advance"]
        if not 1 <= n <= 5000:
            raise ToolError("advance is 1 to 5000 frames")
        S.engine.call("branch_select", b=base, frame=frame)
        cols = []
        for i in range(0, len(addrs), 8):
            args = {"from": frame + 1, "to": frame + n, "fast": a.get("fast", False)}
            args.update({"expr%d" % k: "ram[%d]" % addr for k, addr in enumerate(addrs[i:i + 8])})
            cols += S.engine.call("series", **args)["values"]
        seen = set()
        for k, row in enumerate(zip(*cols)):
            if row not in seen:  # a register that stands still gives the same seed again
                seen.add(row)
                seeds.append(("as %d frames later" % (k + 1), list(row)))
    elif "values" in a:
        for text in a["values"]:
            try:
                row = list(bytes.fromhex(str(text).replace("$", "").replace(",", " ")))
            except ValueError:
                row = []
            if len(row) != len(addrs):
                raise ToolError("a value is %d bytes of hex, one for each byte of rng: %r is not" % (len(addrs), text))
            seeds.append((" ".join("%02X" % v for v in row), row))
    else:
        n = a["random"]
        if not 1 <= n <= 5000:
            raise ToolError("random is 1 to 5000 seeds")
        state = (a.get("seed", 1) * 0x9E3779B97F4A7C15 + 1) & 0xFFFFFFFFFFFFFFFF
        for _ in range(n):
            row = []
            for _ in addrs:
                state = (state * 6364136223846793005 + 1442695040888963407) & 0xFFFFFFFFFFFFFFFF
                row.append(state >> 56)
            seeds.append((" ".join("%02X" % v for v in row), row))
    variants = [("(as it is)", 0, 0, None, None)] + [(label, 0, 0, None, list(zip(addrs, row))) for label, row in seeds]
    report = a.get("report", [])
    rows, _ = run_variants(base, frame, variants, marks, a.get("limit", 3600), S.expr(a["fail"]) if a.get("fail") else None,
                           report, a.get("fast", False), a.get("max_seconds", 120))
    return ("The inputs of branch %d from frame %d, with %s set to %d other values there (%s). A seed the inputs work under reaches the end.\n" % (
        base, frame, "%s-%s" % (fmt_addr(addrs[0]), fmt_addr(addrs[-1])) if len(addrs) > 1 else fmt_addr(addrs[0]), len(seeds),
        "what the branch has there later" if "advance" in a else ("given" if "values" in a else "random"))) + fmt_variants(rows, marks, report, None, "seed")


def t_resync(a):
    status = S.engine.call("status")
    ref = a.get("ref", 0)
    work = a.get("branch", status["branch"])
    if work == 0 or work == ref:
        raise ToolError("resync rewrites the branch it works on: it cannot be branch 0 or the reference (branch_new first)")
    marks = marks_of(a)
    ref_frame = a.get("ref_frame", 0)
    frame = a.get("frame", ref_frame)
    slack = a.get("slack", 120)
    wait_input = parse_input(a["wait_input"]) if "wait_input" in a else None
    fail = S.expr(a["fail"]) if a.get("fail") else None
    fast = a.get("fast", False)
    if slack < 0:
        raise ToolError("slack is a number of frames")

    ref_length = branch_length(ref)
    S.engine.call("branch_select", b=ref, frame=ref_frame)
    ref_marks, _ = run_marks(marks, max(1, min(1000000, ref_length + 600 - ref_frame)), None, fast)
    if ref_marks[0] is None:
        S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
        raise ToolError("the reference (branch %d) never reaches %s from frame %d" % (ref, marks[0][0], ref_frame))

    # From here on the branch is the reference: what the reference does from ref_frame, the branch does from frame.
    S.engine.call("branch_copy", **{"from": ref, "src": ref_frame, "b": work, "frame": frame, "truncate": 1})
    lines = ["mark\treference\tbranch\tsegment\tresult"]
    w, r = frame, ref_frame
    broken = None
    done = 0
    for (name, expr), rf in zip(marks, ref_marks):
        if rf is None:
            lines.append("%s\tnever\t-\t-\tnot in the reference: stopped here" % name)
            break
        seg = rf - r
        waited = 0
        hit = None
        for _ in range(8):
            S.engine.call("branch_select", b=work, frame=w)
            res = S.engine.call("until", expr=expr, limit=max(1, seg + waited + slack), fail=fail, fast=fast)
            if not res["found"]:
                break
            got = res["frame"] - w
            if got <= seg + waited:
                # What is left of the segment's inputs, or of the wait, goes: the next segment starts at the mark.
                if got < seg + waited:
                    S.engine.call("branch_splice", b=work, frame=res["frame"], delete=seg + waited - got)
                hit = res["frame"]
                break
            # It came late, on inputs of the next segment: a wait is put after the segment's own, and it is tried again.
            more = got - (seg + waited)
            at = w + seg + waited
            fill = wait_input if wait_input is not None else (read_inputs(work, at - 1, 1)[0][0] if at else 0)
            S.engine.call("branch_splice", b=work, frame=at, insert=more)
            if fill:
                write_inputs(work, at, bytes([fill]) * more)
            waited += more
        if hit is None:
            if waited:
                S.engine.call("branch_splice", b=work, frame=w + seg, delete=waited)
            broken = (name, expr, w, seg)
            why = "the fail condition held at frame %d" % res["frame"] if res.get("failed") else (
                "not within %d frames" % (seg + waited + slack) if not res["found"] else "the wait does not settle")
            lines.append("%s\t%d\tnever\t%d -> ?\tBROKEN: %s" % (name, rf, seg, why))
            break
        got = hit - w
        lines.append("%s\t%d\t%d (%+d)\t%d -> %d%s\t%s" % (name, rf, hit, hit - rf, seg, got, " (%+d)" % (got - seg) if got != seg else "",
                                                          "same" if got == seg else ("%d frames of wait added" % (got - seg) if got > seg else "%d frames earlier" % (seg - got))))
        w, r = hit, rf
        done += 1
    length = branch_length(work)
    S.engine.call("branch_select", b=work, frame=w)
    lines.append("%d of %d segments replay with the reference's inputs. Branch %d is %d frames (the reference %d: %+d)." % (
        done, len(marks), work, length, ref_length, length - ref_length))
    if broken:
        lines.append("The inputs stop working in the segment that ends at %s: it starts at frame %d of branch %d (selected, and there now) and took %d frames in the "
                     "reference. Find new inputs for it (beam_search from frame %d with cond = that mark, or variants), then resync again from there: "
                     "ref_frame=%d, frame=the frame the mark then holds at." % (broken[0], broken[2], work, broken[3], broken[2], r + broken[3]))
    else:
        lines.append("Everything after the last mark is the reference's inputs, moved with it.")
    return "\n".join(lines)


RULES = {
    "no_lr": ("left+right", lambda p1, p2, cmd: (p1 & 0xC0) == 0xC0 or (p2 & 0xC0) == 0xC0),
    "no_ud": ("up+down", lambda p1, p2, cmd: (p1 & 0x30) == 0x30 or (p2 & 0x30) == 0x30),
    "no_reset": ("a reset or power cycle after frame 0", lambda p1, p2, cmd: cmd != 0),
    "no_pad2": ("input on controller 2", lambda p1, p2, cmd: p2 != 0),
}


def rule_violations(branch, start, n, rules):
    """-> {rule: [frames]}"""
    for rule in rules:
        if rule not in RULES:
            raise ToolError("unknown rule %r (there are: %s)" % (rule, ", ".join(RULES)))
    p1, p2, cmd = read_inputs(branch, start, n)
    out = {}
    for rule in rules:
        test = RULES[rule][1]
        out[rule] = [start + i for i in range(n) if (p1[i] | p2[i] | cmd[i]) and test(p1[i], p2[i], cmd[i]) and not (rule == "no_reset" and start + i == 0)]
    return out


def fmt_violations(found):
    lines = []
    for rule, frames in found.items():
        if frames:
            lines.append("  %s: %s on %d frames, first at %s%s" % (rule, RULES[rule][0], len(frames), ", ".join(str(f) for f in frames[:8]), " ..." if len(frames) > 8 else ""))
        else:
            lines.append("  %s: none (%s)" % (rule, RULES[rule][0]))
    return lines


def t_check_inputs(a):
    r = S.engine.call("inputs", **{"from": 0, "n": 1, "branch": a.get("branch")})
    first = a.get("from", 0)
    last = a.get("to", r["length"] - 1)
    if last < first:
        return "Branch %d has no frames there." % r["of_branch"]
    found = rule_violations(r["of_branch"], first, last - first + 1, a.get("rules", ["no_lr", "no_ud"]))
    return "\n".join(["Branch %d, frames %d-%d:" % (r["of_branch"], first, last)] + fmt_violations(found))


def import_movie(path):
    full = os.path.abspath(os.path.join(ROOT, path))
    if not os.path.exists(full):
        raise ToolError("%s does not exist" % full)
    return S.engine.call("branch_import", path=full)["new_branch"]


def t_verify(a):
    status = S.engine.call("status")
    marks = [(str(m["name"]), S.expr(m["expr"])) for m in a.get("marks", [])] + [("end", S.expr(a["end"]))]
    rules = a.get("rules", ["no_lr", "no_ud"])
    tmp = None
    b = None
    try:
        if a.get("movie"):
            what = a["movie"]
            b = import_movie(a["movie"])
        else:
            # The branch as a movie file, read back: what is checked is what an export gives, played from power-on.
            src = a.get("branch", status["branch"])
            what = "branch %d" % src
            fd, tmp = tempfile.mkstemp(suffix=".fm2", prefix="pnes-verify-")
            os.close(fd)
            S.engine.call("export", b=src, path=tmp)
            b = S.engine.call("branch_import", path=tmp)["new_branch"]
        length = branch_length(b)
        found = rule_violations(b, 0, length, rules)
        p1, p2, cmd = read_inputs(b, 0, length)
        last_input = max((i for i in range(length) if p1[i] | p2[i] | cmd[i]), default=-1)
        S.engine.call("branch_select", b=b, frame=0)
        frames, _ = run_marks(marks, max(1, min(1000000, length + a.get("past_end", 600))))
    finally:
        S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
        if b is not None:
            S.engine.call("branch_delete", b=b)
        if tmp:
            try:
                os.unlink(tmp)
            except OSError:
                pass
    ok = frames[-1] is not None and not any(found.values())
    lines = ["%s: %s, played from power-on on the interpreter: %d frames, last input on frame %d." % ("PASS" if ok else "FAIL", what, length, last_input)]
    for (name, _), f in zip(marks, frames):
        lines.append("  %s: %s" % (name, "frame %d" % f if f is not None else "NEVER"))
    lines.append("input rules:")
    lines += fmt_violations(found)
    return "\n".join(lines)


def movie_hunks(A, B, window=24, reach=900, most=40):
    """How movie B is made out of movie A (frames as tuples): [(kind, frame in A, frame in B, frames of A, frames of B)],
    and whether it gave up."""
    hunks = []
    i = j = 0
    la, lb = len(A), len(B)
    while i < la and j < lb:
        if A[i] == B[j]:
            i += 1
            j += 1
            continue
        if len(hunks) == most:
            return hunks, True
        best = None
        for k in range(1, reach + 1):
            # Told apart by what follows: a stretch that is the same again in both.
            if A[i + k:i + k + window] == B[j + k:j + k + window] and (i + k < la or j + k < lb):
                best = ("changed", k, k)
            elif A[i + k:i + k + window] == B[j:j + window]:
                best = ("removed", k, 0)
            elif A[i:i + window] == B[j + k:j + k + window]:
                best = ("added", 0, k)
            if best:
                break
        if not best:
            hunks.append(("rest", i, j, la - i, lb - j))
            return hunks, False
        hunks.append((best[0], i, j, best[1], best[2]))
        i += best[1]
        j += best[2]
    if i < la or j < lb:
        hunks.append(("removed" if i < la else "added", i, j, la - i, lb - j))
    return hunks, False


def t_movie_diff(a):
    status = S.engine.call("status")
    temp = []
    try:
        sides = []
        for key in ("a", "b"):
            v = a[key]
            if isinstance(v, str):
                b = import_movie(v)
                temp.append(b)
                sides.append((v, b))
            else:
                sides.append(("branch %d" % v, v))
        data = []
        for _, b in sides:
            n = branch_length(b)
            data.append(list(zip(*read_inputs(b, 0, n))) if n else [])
        table = None
        if a.get("marks"):
            marks = [(str(m["name"]), S.expr(m["expr"])) for m in a["marks"]]
            table = []
            for (_, b), frames in zip(sides, data):
                S.engine.call("branch_select", b=b, frame=0)
                table.append(run_marks(marks, max(1, min(1000000, len(frames) + 600)), None, a.get("fast", False))[0])
    finally:
        S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
        for b in temp:
            S.engine.call("branch_delete", b=b)
    A, B = data
    lines = ["a: %s, %d frames. b: %s, %d frames (%+d)." % (sides[0][0], len(A), sides[1][0], len(B), len(B) - len(A))]
    if A == B:
        lines.append("The inputs are identical.")
    else:
        hunks, more = movie_hunks(A, B)
        lines.append("First difference at frame %d. How b is made out of a (frame in a / frame in b):" % hunks[0][1])

        def show(frames):
            text = fold_inputs(bytes(f[0] for f in frames[:64]))
            extra = " (and controller 2 or a reset)" if any(f[1] or f[2] for f in frames) else ""
            return text + (" ..." if len(frames) > 64 else "") + extra

        for kind, i, j, na, nb in hunks:
            if kind == "changed":
                lines.append("  %d / %d: %d frames changed: %s  ->  %s" % (i, j, na, show(A[i:i + na]), show(B[j:j + nb])))
            elif kind == "removed":
                lines.append("  %d / %d: %d frames of a are not in b: %s" % (i, j, na, show(A[i:i + na])))
            elif kind == "added":
                lines.append("  %d / %d: %d frames of b are not in a: %s" % (i, j, nb, show(B[j:j + nb])))
            else:
                lines.append("  %d / %d: from here the two have nothing in common that was found (%d and %d frames left)" % (i, j, na, nb))
        if more:
            lines.append("  ... and more: only the first %d differences are listed." % len(hunks))
    if table:
        lines.append("milestone\ta\tb")
        for i, (name, _) in enumerate(marks):
            fa, fb = table[0][i], table[1][i]
            lines.append("%s\t%s\t%s" % (name, "never" if fa is None else fa, "never" if fb is None else ("%d (%+d)" % (fb, fb - fa) if fa is not None else fb)))
    return "\n".join(lines)


def t_state_save(a):
    r = S.engine.call("state_save", name=a["name"])
    return "State %r saved%s.\n%s" % (a["name"], "" if r["exact"] else " (not a state the branch produces: poked, or run on the JIT)", S.where(r))


def t_state_load(a):
    r = S.engine.call("state_load", name=a["name"])
    return ("Back in state %r. Running on from here follows the branch's inputs; a seek drops it again (it stays saved). "
            "Tools that take live=true start from it.\n%s" % (a["name"], S.where(r)))


def t_state_list(a):
    r = S.engine.call("state_list")
    if not r["states"]:
        return "No states."
    return "\n".join("%s: branch %d, frame %d%s" % (s["name"], s["branch"], s["frame"], "" if s["exact"] else " (poked or JIT)") for s in r["states"])


def t_state_delete(a):
    if bool(a.get("all")) == ("name" in a):
        raise ToolError("give name, or all=true")
    S.engine.call("state_delete", name=a.get("name"), all=a.get("all", False))
    return "Deleted."


def t_eval(a):
    exprs = a["exprs"]
    if not isinstance(exprs, list) or not exprs:
        raise ToolError("exprs is a list of expressions")
    values = eval_exprs(exprs)
    r = S.engine.call("status")
    return "\n".join("%s = %d ($%X)" % (e, v, v & 0xFFFFFFFFFFFFFFFF if v < 0 else v) for e, v in zip(exprs, values)) + "\n" + S.where(r)


FCEUX = os.environ.get("PNES_TAS_FCEUX", "")  # the FCEUX program that verify_fceux starts: its path, or a command as a JSON list

FCEUX_LUA = """-- written by pnes-tas: the RAM after the frames asked for, then out
emu.speedmode("maximum")
local want = {%s}
local out = assert(io.open(%s, "wb"))
local n, at = 0, 1
while at <= #want do
	emu.frameadvance()
	n = n + 1
	if n == want[at] then
		out:write(memory.readbyterange(0, 2048))
		out:flush()
		at = at + 1
	end
end
out:close()
emu.exit()
"""


def lua_string(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def t_verify_fceux(a):
    if not FCEUX:
        raise ToolError("PNES_TAS_FCEUX is not set: give the server the path of the FCEUX program in its environment")
    if not S.rom:
        raise ToolError("no ROM loaded")
    status = S.engine.call("status")
    b = a.get("branch", status["branch"])
    length = branch_length(b)
    frames = sorted(set(a.get("frames") or [max(1, length * k // 8) for k in range(1, 9)]))
    if not frames or frames[0] < 1 or len(frames) > 256:
        raise ToolError("frames is 1 to 256 frame numbers, from 1 on")
    work = tempfile.mkdtemp(prefix="pnes-fceux-")
    try:
        movie, script, dump = (os.path.join(work, n) for n in ("movie.fm2", "dump.lua", "ram.bin"))
        S.engine.call("export", b=b, path=movie)
        with open(script, "w") as f:
            f.write(FCEUX_LUA % (", ".join(str(n) for n in frames), lua_string(dump)))
        cmd = (json.loads(FCEUX) if FCEUX.startswith("[") else [FCEUX]) + [
            "-playmovie", movie, "-lua", script, "-readonly", "1", S.rom]
        kwargs = {}
        if os.name == "nt":  # minimized, and without taking the focus: it is the user's desktop
            info = subprocess.STARTUPINFO()
            info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            info.wShowWindow = 7
            kwargs["startupinfo"] = info
        try:
            proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **kwargs)
        except OSError as e:
            raise ToolError("unable to start %s: %s" % (cmd[0], e))
        try:
            proc.wait(timeout=a.get("max_seconds", 300))
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        try:
            with open(dump, "rb") as f:
                theirs = f.read()
        except OSError:
            theirs = b""
        got = len(theirs) // 2048
        lines = ["FCEUX played branch %d (%d frames) and gave its RAM at %d of %d frames. Bytes that differ from pnes, the stack page left out:" % (b, length, got, len(frames))]
        bad = 0
        for i, n in enumerate(frames[:got]):
            S.engine.call("branch_select", b=b, frame=n)
            ours = bytes.fromhex(S.engine.call("ram", addr=0, n=2048)["data"])
            diff = [x for x in range(2048) if not 0x100 <= x < 0x200 and ours[x] != theirs[i * 2048 + x]]
            bad += bool(diff)
            lines.append("  frame %d: %s" % (n, "the same" if not diff else "%d bytes, first at %s" % (len(diff), ", ".join("$%04X (pnes %02X, FCEUX %02X)" % (x, ours[x], theirs[i * 2048 + x]) for x in diff[:6]))))
        if got < len(frames):
            lines.append("FCEUX did not get to frame %d: it stopped, was closed, or ran out of time (max_seconds). A Lua error leaves a dialog open in its window." % frames[got])
        lines.append("%s" % ("IN SYNC at every frame compared." if got == len(frames) and not bad else
                             "A frame that differs on a lag frame only (the two end such a frame a few instructions apart) is not a desync: compare a frame later, and the end state."))
    finally:
        S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
        shutil.rmtree(work, ignore_errors=True)
    return "\n".join(lines)


def temp_path(name):
    """A file that is only of use for a moment, like the movie a window is opened on."""
    if not SESSION_DIR:
        return os.path.join(S.dir(), name)
    os.makedirs(os.path.join(SESSION_DIR, "temp"), exist_ok=True)
    return os.path.join(SESSION_DIR, "temp", name)


def t_open_gui(a):
    status = S.engine.call("status")
    branch = a.get("branch", status["branch"])
    path = temp_path("gui-branch%d.fm2" % branch)
    S.engine.call("export", b=branch, path=path)
    subprocess.Popen(gui_command() + [S.rom, "--gui", "--replay", path], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True, cwd=ROOT)
    return "Opened branch %d in the pnes window (movie written to %s)." % (branch, path)


def gui_command():
    cmd = os.environ.get("PNES_TAS_GUI")
    cmd = cmd.split() if cmd else [os.path.join(ROOT, "bin", "pnes" + EXE)]
    if not (os.path.exists(cmd[0]) or shutil.which(cmd[0])):
        raise ToolError("%s is missing: run `make` in %s" % (cmd[0], ROOT))
    return cmd


PLAY_KEYS = """Keys: arrows = d-pad, X = A, Z = B, S = Start, A = Select.
Space pauses. While paused the buttons you press add up as the input of the next frame (shown as Next:), '.' runs that frame, Esc clears them.
',' goes back a frame, Shift+',' a second (hold to repeat). Hold F to fast forward.
F1-F10 load a save state, Shift+F1-F10 save one.
Ctrl+R resets, Ctrl+Shift+R powers off and on: with the next frame, as part of the movie.
B bookmarks the frame: type a note, Enter. A bookmark is a save state with a title: it is what the TAS tools pick up (bookmark_list)."""


def t_play(a):
    rom = os.path.abspath(os.path.join(ROOT, a["rom"])) if a.get("rom") else S.rom
    if not rom:
        raise ToolError("give a rom, or load one first")
    if not os.path.exists(rom):
        raise ToolError("%s does not exist" % rom)
    args = [rom, "--gui", "--emu"]
    start = "power-on"
    if STUDIO_PLAYGROUND and "branch" not in a and "frame" not in a:
        return ("No window was opened: pnes-studio already has %s in its Playground tab (Alt+4). The user plays and bookmarks there, "
                "at any time; bookmark_list shows what they added.\n%s" % (os.path.basename(rom), PLAY_KEYS))
    if "branch" in a or "frame" in a:
        if rom != S.rom:
            raise ToolError("branch and frame are of the loaded ROM")
        status = S.engine.call("status")
        branch = a.get("branch", status["branch"])
        frame = a.get("frame", status["frame"])
        path = temp_path("play-branch%d.fm2" % branch)
        frame = min(frame, S.engine.call("export", b=branch, path=path)["length"])
        args += ["--resume", path, "--at", str(frame)]
        start = "frame %d of branch %d" % (frame, branch)
    proc = subprocess.Popen(gui_command() + args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True, cwd=ROOT)
    time.sleep(0.7)
    if proc.poll():
        raise ToolError("the window did not open")
    return "The pnes window is open on %s, from %s. It runs on its own: play, bookmark with B, then come back here.\n%s" % (os.path.basename(rom), start, PLAY_KEYS)


SAVESTATE_MAX_TEXT = 4096


def read_savestate_info(path):
    """What a save state file of the pnes window says about itself: its frame, lag, time, ROM, title and note. None for a
    file that is not one, or that says more than it holds: nothing in it is believed further than it can be checked."""
    try:
        with open(path, "rb") as f:
            head = f.read(60)
            if len(head) < 60 or head[:8] != b"PNESSAVE":
                return None
            version, frame, lag, snap_size = struct.unpack_from("<IIII", head, 8)
            saved_at, = struct.unpack_from("<Q", head, 24)
            title_len, note_len = struct.unpack_from("<II", head, 52)
            if version not in (3, 4) or frame > 100000000 or not 0 < snap_size <= (64 << 20) or title_len > SAVESTATE_MAX_TEXT or note_len > SAVESTATE_MAX_TEXT:
                return None
            title, note = f.read(title_len), f.read(note_len)
            if len(title) != title_len or len(note) != note_len or os.fstat(f.fileno()).st_size < 60 + title_len + note_len + snap_size + 2 * frame:
                return None
    except OSError:
        return None

    def text(raw):
        return "".join(chr(c) if 0x20 <= c < 0x7F else "?" for c in raw)

    return {"frame": frame, "lag": lag, "saved_at": saved_at if saved_at < (1 << 40) else 0, "rom": head[32:52].hex(), "title": text(title), "note": text(note)}


def read_bookmarks():
    """The bookmarks of the loaded ROM: the save states with a bookmark's name, <rom>-bm-<id>.pnessave, where the game
    keeps its save states."""
    if not S.sha1:
        raise ToolError("no ROM loaded")
    try:
        names = os.listdir(SAVE)
    except OSError:
        return []
    marks = []
    for name in names:
        m = re.fullmatch(re.escape(S.sha1) + r"-bm-([1-9][0-9]{0,5})\.pnessave", name)
        info = read_savestate_info(os.path.join(SAVE, name)) if m else None
        if info and info["rom"] == S.sha1:
            marks.append({"id": int(m.group(1)), "frame": info["frame"], "lag": info["lag"], "text": info["title"], "note": info["note"], "file": name,
                          "time": time.strftime("%Y-%m-%d %H:%M", time.localtime(info["saved_at"]))})
    return sorted(marks, key=lambda mark: mark["id"])


def fmt_bookmark_text(m):
    title = m.get("text") or "(no title)"
    note = m.get("note") or ""
    return ("%s -- %s" % (title, note)) if note else title


def t_bookmark_list(a):
    marks = read_bookmarks()
    if not marks:
        return ("No bookmarks in this session. They are made in pnes-studio's Playground tab (Alt+4), with B." if STUDIO_PLAYGROUND
                else "No bookmarks for this ROM. They are made in the pnes window (play), with B.")
    return "\n".join("#%d  frame %d, lag %d  [%s]  %s" % (m["id"], m["frame"], m["lag"], m["time"], fmt_bookmark_text(m)) for m in marks)


def t_bookmark_import(a):
    marks = read_bookmarks()
    want = a.get("ids")
    if want is not None:
        missing = [i for i in want if i not in [m["id"] for m in marks]]
        if missing:
            raise ToolError("no bookmark %s" % ", ".join("#%d" % i for i in missing))
        marks = [m for m in marks if m["id"] in want]
    if not marks:
        raise ToolError("no bookmarks to import")
    lines = []
    for m in marks:
        try:
            # A save state is the movie that leads to it.
            r = S.engine.call("branch_import", path=os.path.join(SAVE, m["file"]))
        except ToolError as e:
            lines.append("#%d: not imported: %s" % (m["id"], e))
            continue
        lines.append("#%d -> branch %d, frame %d  %s" % (m["id"], r["new_branch"], m["frame"], fmt_bookmark_text(m)))
    return ("Each bookmark is the last frame of a branch of its own: the movie that was played to get there. "
            "Go to one with branch_select(branch, frame); searches start from the frame given on the selected branch.\n" + "\n".join(lines))


def t_bookmark_delete(a):
    marks = read_bookmarks()
    if a.get("all"):
        gone = marks
    elif "id" in a:
        gone = [m for m in marks if m["id"] == a["id"]]
        if not gone:
            raise ToolError("no bookmark #%d" % a["id"])
    else:
        raise ToolError("give an id, or all")
    for m in gone:
        try:
            os.remove(os.path.join(SAVE, m["file"]))
        except OSError as e:
            raise ToolError("unable to delete bookmark #%d: %s" % (m["id"], e))
    return "Deleted %d bookmark%s." % (len(gone), "" if len(gone) == 1 else "s")


def atomic_write_json(path, payload):
    if not path:
        return
    try:
        parent = os.path.dirname(path)
        if parent:
            os.makedirs(parent, exist_ok=True)
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(payload, f)
        os.replace(tmp, path)
    except OSError:
        pass


def capture_png_to_file(dst_path, branch=None, frame=None, scale=2):
    if not S.rom or not (S.engine.proc and S.engine.proc.poll() is None):
        return ""
    status = None
    switched = False
    try:
        if branch is not None:
            status = S.engine.call("status")
            if status.get("loaded") and status.get("branch") != branch:
                S.engine.call("branch_select", b=branch, frame=frame if frame is not None else 0)
                switched = True
        fd, raw_path = tempfile.mkstemp(suffix=".rgba")
        os.close(fd)
        try:
            r = S.engine.call("screenshot", frame=frame, path=raw_path)
            with open(raw_path, "rb") as f:
                raw = f.read()
        finally:
            try:
                os.unlink(raw_path)
            except OSError:
                pass
        png = png_from_rgba(raw, r["width"], r["height"], scale)
        parent = os.path.dirname(dst_path)
        if parent:
            os.makedirs(parent, exist_ok=True)
        tmp = dst_path + ".tmp"
        with open(tmp, "wb") as f:
            f.write(png)
        os.replace(tmp, dst_path)
        return dst_path
    except (ToolError, OSError):
        return ""
    finally:
        if switched and status and status.get("loaded"):
            try:
                S.engine.call("branch_select", b=status["branch"], frame=status["frame"])
            except ToolError:
                pass


PASS_KEYS = (("pass", 0), ("started", ""), ("ended", ""), ("summary", ""), ("movie", ""), ("movie_frames", 0), ("original", ""), ("original_frames", 0))


def read_passes():
    """The findings as they are in FINDINGS_FILE: one pass after the other, each with its findings, the last one
    still going on when it has no "ended". A file of before there were passes is one pass, and ended."""
    found = read_json(FINDINGS_FILE)
    passes = found.get("passes")
    if not isinstance(passes, list):
        if not isinstance(found.get("findings"), list):
            return []
        passes = [dict(found, started=found.get("time", ""), ended=found.get("time", ""))]
    out = []
    for ps in passes:
        if isinstance(ps, dict):
            # What is said of a pass comes before its findings: pnes-studio reads it so.
            one = {key: ps.get(key) or default for key, default in PASS_KEYS}
            one["pass"] = one["pass"] or len(out) + 1
            one["findings"] = [f for f in ps.get("findings") or [] if isinstance(f, dict)]
            out.append(one)
    return out


def write_passes(passes):
    atomic_write_json(FINDINGS_FILE, {
        "ts": time.time(),
        "rom": os.path.basename(S.rom) if S.rom else str(read_json(FINDINGS_FILE).get("rom") or ""),
        "rom_path": S.rom or str(read_json(FINDINGS_FILE).get("rom_path") or ""),
        "passes": passes,
    })
    write_report()


def read_pass_report(n):
    try:
        with open(PASS_REPORT_FILE % n, encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return ""


def write_pass_report(n, text):
    path = PASS_REPORT_FILE % n
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path + ".tmp", "w", encoding="utf-8", newline="\n") as f:
        f.write(text.strip() + "\n")
    os.replace(path + ".tmp", path)


def under_heading(text, level):
    """Markdown with its headings moved down so that the biggest of them is of `level`: a text of its own that goes
    under a heading of another. What is in a code block is left as it is."""
    lines = text.replace("\r\n", "\n").split("\n")
    heads = []
    fenced = False
    for i, line in enumerate(lines):
        if line.lstrip().startswith(("```", "~~~")):
            fenced = not fenced
        elif not fenced:
            m = re.match(r"(#{1,6})\s", line)
            if m:
                heads.append((i, len(m.group(1))))
    shift = level - min(n for _, n in heads) if heads else 0
    if shift > 0:
        for i, n in heads:
            lines[i] = "#" * min(6, n + shift) + lines[i][n:]
    return "\n".join(lines)


def md_cell(value):
    return " ".join(str(value).split()).replace("|", "\\|")


def write_report():
    """The session as a text to read. Of a pass that was ended it is what the agent wrote of it (end_pass), all of it
    and as it was written, with a table of the files that go with it. A pass that still goes on, or one of before
    there was such a text, is its findings one after the other. The activity is at the end. Written again whenever
    any of it changes, so that it is there however the session ends."""
    if not SESSION_DIR:
        return

    def rel(path):  # from where the report is
        return os.path.relpath(path, FINDINGS_DIR).replace("\\", "/") if path and os.path.exists(path) else ""

    passes = read_passes()
    rom = os.path.basename(S.rom) if S.rom else str(read_json(FINDINGS_FILE).get("rom") or "")
    lines = ["# %s: %s" % (os.path.basename(os.path.abspath(SESSION_DIR)), rom or "NES ROM"), ""]
    for ps in passes:
        items = [f for f in ps["findings"] if isinstance(f, dict)]
        text = read_pass_report(ps["pass"]) if ps["ended"] else ""
        lines += ["## Pass %s" % ps["pass"], "", "Ended %s." % ps["ended"] if ps["ended"] else "Still going on: begun %s." % ps["started"], ""]
        if ps["summary"]:
            lines += ["> %s" % " ".join(str(ps["summary"]).split()), ""] if text else ["### Summary", "", str(ps["summary"]), ""]
        if text:
            lines += [under_heading(text, 3), ""]
        if rel(ps["movie"]):
            # The whole movie: what to play, and against what.
            lines += ["### The movie", "", "- **Movie:** `%s` (%s frames)" % (rel(ps["movie"]), ps["movie_frames"])]
            if ps["original"]:
                lines += ["- **Made from:** `%s` (%s frames)" % (ps["original"], ps["original_frames"]),
                          "- **One beside the other:** `pnes \"%s\" --replay \"%s\" --replay \"%s\"`" % (
                              read_json(FINDINGS_FILE).get("rom_path") or rom, ps["original"], ps["movie"]),
                          "- **Where they differ:** the same with `--diff`"]
            lines.append("")
        if items and text:
            # What the text is about is in it. This is where the movie and the picture of each finding are.
            lines += ["### Findings posted (%d)" % len(items), "",
                      "| # | Type | Finding | Start frame | Hit frame | Frames saved | Movie | Screenshot |",
                      "|---|---|---|---|---|---|---|---|"]
            for i, f in enumerate(items):
                frames = [f[key] if isinstance(f.get(key), int) and f[key] >= 0 else "" for key in ("start_frame", "hit_frame")]
                files = ["`%s`" % rel(f.get(key)) if rel(f.get(key)) else "" for key in ("fm2", "screenshot")]
                lines.append("| %s |" % " | ".join(md_cell(v) for v in [i + 1, f.get("type", ""), f.get("title", "")] + frames + [f.get("frames_saved") or ""] + files))
            lines.append("")
        elif items:
            lines += ["### Findings (%d)" % len(items), ""]
            for i, f in enumerate(items):
                lines += ["#### %d. [%s] %s" % (i + 1, f.get("type", ""), f.get("title", "")), ""]
                for label, key in (("Start frame", "start_frame"), ("Hit frame", "hit_frame")):
                    if isinstance(f.get(key), int) and f[key] >= 0:
                        lines.append("- **%s:** %d" % (label, f[key]))
                if f.get("frames_saved"):
                    lines.append("- **Frames saved:** %s" % f["frames_saved"])
                for label, key in (("Movie", "fm2"), ("Screenshot", "screenshot")):
                    if rel(f.get(key)):
                        lines.append("- **%s:** `%s`" % (label, rel(f[key])))
                lines += ["", str(f.get("description", "")), ""]
    if not passes:
        lines += ["No findings reported yet: this is the activity so far.", ""]
    if S.activity:
        lines += ["## Activity log (%d)" % len(S.activity), "", "What was posted to the Activity tab as the session went, oldest first.", ""]
        for e in S.activity:
            shot = rel(e.get("screenshot"))
            lines.append("- `[%s]` **%s** (f%s): %s%s" % (e.get("time", ""), e.get("kind", ""), e.get("frame", 0), e.get("message", ""), " (`%s`)" % shot if shot else ""))
        lines.append("")
    try:
        os.makedirs(FINDINGS_DIR, exist_ok=True)
        path = os.path.join(FINDINGS_DIR, "report.md")
        with open(path + ".tmp", "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        os.replace(path + ".tmp", path)
    except OSError:
        pass


def t_report_progress(a):
    kind = a["kind"]
    if kind not in PROGRESS_KINDS:
        raise ToolError("kind must be one of: %s" % ", ".join(PROGRESS_KINDS))
    msg = " ".join(a["message"].strip().split())
    if not msg:
        raise ToolError("message is empty")
    idx = S.activity[-1]["id"] + 1 if S.activity else 1
    frame = a.get("frame")
    branch = a.get("branch")
    shot_path = ""
    if a.get("screenshot", True) and S.rom:
        shot_path = capture_png_to_file(os.path.join(MEDIA_DIR, "prog-%d.png" % idx), branch=branch, frame=frame, scale=2)
    entry = {
        "id": idx,
        "ts": time.time(),
        "time": time.strftime("%H:%M:%S"),
        "kind": kind,
        "message": msg,
        "frame": int(frame) if frame is not None else int(S.frame),
        "screenshot": shot_path,
    }
    S.activity.append(entry)
    atomic_write_json(ACTIVITY_FILE, {
        "rom": os.path.basename(S.rom) if S.rom else "",
        "updated_at": time.time(),
        "items": S.activity,
    })
    write_report()
    return "Progress logged (#%d%s)." % (idx, ", screenshot saved" if shot_path else "")


def t_report_finding(a):
    ftype = a["type"]
    if ftype not in FINDING_TYPES:
        raise ToolError("type must be one of: %s" % ", ".join(FINDING_TYPES))
    title = a["title"].strip()
    if not title:
        raise ToolError("a finding needs a title")
    branch = a.get("branch")
    start_frame = a.get("start_frame")
    hit_frame = a.get("hit_frame")
    if ftype in ("input_sequence", "improvement"):
        if start_frame is None or start_frame < 0:
            raise ToolError("%s requires a non-negative integer start_frame" % ftype)
        if S.rom and (branch is None or branch < 0):
            raise ToolError("%s requires branch (so the replay can be exported for playback)" % ftype)

    # The pass that goes on, or the one this finding begins.
    passes = read_passes()
    if not passes or passes[-1]["ended"]:
        passes.append(dict(PASS_KEYS, findings=[]))
        passes[-1].update({"pass": passes[-2]["pass"] + 1 if len(passes) > 1 else 1, "started": time.strftime("%Y-%m-%d %H:%M:%S")})
    cur = passes[-1]
    n = len(cur["findings"]) + 1

    fm2_path = ""
    shot_path = ""
    if S.rom and branch is not None:
        saved_status = None
        if S.engine.proc and S.engine.proc.poll() is None:
            try:
                saved_status = S.engine.call("status")
            except ToolError:
                saved_status = None
        try:
            os.makedirs(FINDINGS_DIR, exist_ok=True)
            fm2_path = os.path.join(FINDINGS_DIR, "pass-%d-finding-%d.fm2" % (cur["pass"], n))
            length = S.engine.call("export", b=branch, path=fm2_path)["length"]
            snap_frame = hit_frame if hit_frame is not None else (start_frame if start_frame is not None else max(0, length - 1))
            shot_path = capture_png_to_file(os.path.join(FINDINGS_DIR, "pass-%d-finding-%d.png" % (cur["pass"], n)), branch=branch, frame=snap_frame, scale=2)
        finally:
            if saved_status and saved_status.get("loaded"):
                try:
                    S.engine.call("branch_select", b=saved_status["branch"], frame=saved_status["frame"])
                except ToolError:
                    pass

    cur["findings"].append({
        "id": n,
        "type": ftype,
        "title": title,
        "description": a["description"].strip(),
        "start_frame": start_frame if start_frame is not None else -1,
        "hit_frame": hit_frame if hit_frame is not None else -1,
        "frames_saved": a.get("frames_saved") or 0,
        "verified": True,
        "fm2": fm2_path,
        "screenshot": shot_path,
    })
    write_passes(passes)
    return "Finding %d of pass %d recorded%s. The user sees it in the Activity tab now%s." % (
        n, cur["pass"], " (the first of a new pass)" if 1 == n else "", ", and can play it back" if fm2_path else "")


def t_end_pass(a):
    summary = a["summary"].strip()
    if not summary:
        raise ToolError("summary is required")
    # A movie that was made better is a finding as a whole: what the user asked for is the movie.
    movie_branch = a.get("movie_branch")
    if movie_branch is not None and movie_branch < 0:
        raise ToolError("movie_branch is the number of a branch")
    passes = read_passes()
    if not passes or passes[-1]["ended"]:
        raise ToolError("there is no pass to end: nothing was reported since the last one was ended. What was tried and ruled out is a "
                        "finding as well (dead_end): report it with report_finding, then end the pass")
    cur = passes[-1]
    if movie_branch is None and S.movie and any(f.get("type") == "improvement" for f in cur["findings"]):
        raise ToolError("the movie that was loaded was improved, so the whole improved movie belongs with the pass: give movie_branch, "
                        "the branch that has all of it, from its first frame to its last, with every improvement in it")

    report = (a.get("report") or "").strip()
    if len(report) < REPORT_MIN:
        raise ToolError("report is the write-up of the whole pass, and %s: it is what the user reads afterwards and keeps (report.md), so it is everything "
                        "you would tell them in the chat, in full. In Markdown: what was asked and how you went about it, every finding with how it works "
                        "and its numbers, what looked promising and was not proven, every dead end with why it fails, what is left to try. Tables where "
                        "there are rows to compare" % ("this one is too short for that" if report else "there is none"))

    if movie_branch is not None and S.rom:
        os.makedirs(FINDINGS_DIR, exist_ok=True)
        # The movie of every pass is kept: the first has the name alone, the ones after it their number as well.
        stem = os.path.splitext(os.path.basename(S.movie or S.rom))[0] + ("-improved" if S.movie else "-movie")
        cur["movie"] = os.path.join(FINDINGS_DIR, "%s%s.fm2" % (stem, "-%d" % cur["pass"] if cur["pass"] > 1 else ""))
        cur["movie_frames"] = S.engine.call("export", b=movie_branch, path=cur["movie"])["length"]
        cur["original"] = S.movie or ""
        cur["original_frames"] = S.movie_frames if S.movie else 0
    write_pass_report(cur["pass"], report)
    cur["summary"] = summary
    cur["ended"] = time.strftime("%Y-%m-%d %H:%M:%S")
    write_passes(passes)
    count = len(cur["findings"])
    return "Pass %d ended with %d finding%s%s. They are kept with the session, and what you wrote of the pass is its report.md. If the user asks for more, the next finding begins pass %d." % (
        cur["pass"], count, "" if 1 == count else "s", ", and the whole movie as %s" % os.path.basename(cur["movie"]) if cur["movie"] else "", cur["pass"] + 1)


EXPR_HELP = ("Expressions: ram[addr] ram16[addr] (addr may be computed), prev(...) = the same against the reference state, "
             "a x y sp pc frame lag input input2, numbers 12 $0C 0x0C %1100, operators || && | ^ & == != < <= > >= << >> + - * / % - ! ~, "
             "functions s8 s16 abs min max. Labels can be used as addresses.")
INPUT_HELP = "Inputs are button letters: R L D U T(start) S(select) B A, e.g. 'RB', 'R.....B.', '' for nothing, or a byte like '$82'."


def P(type_, desc, **extra):
    d = {"type": type_, "description": desc}
    d.update(extra)
    return d


INT = lambda desc: P("integer", desc)
STR = lambda desc: P("string", desc)
BOOL = lambda desc: P("boolean", desc)
ADDR = lambda desc: {"type": ["integer", "string"], "description": desc + " (number, '$hex' or a label)"}
SEGMENTS = {
    "type": "array",
    "description": "The window to brute force, as a chain of segments tried in order. Each: {frames, buttons, always, exclude, inputs}. "
                   "buttons: every combination of these buttons is tried each frame ('RLAB' = 12 inputs since left+right is excluded by default). "
                   "always: buttons held in all of them. exclude: combinations never pressed together, default ['LR','UD'] ([] allows everything). "
                   "inputs: an explicit list of inputs instead of buttons. Example: 3 frames of RLAB, then 2 frames of only left/right, then 1 of everything: "
                   "[{frames:3,buttons:'RLAB'},{frames:2,buttons:'RL'},{frames:1,buttons:'RLDUTSBA'}]. At most 64 frames in total.",
    "items": {"type": "object"},
}
SEARCH_PROPS = {
    "frame": INT("Start frame (default: the current frame). The window's first input is this frame's."),
    "segments": SEGMENTS,
    "cond": STR("What makes a sequence a hit. prev() is the start state. " + EXPR_HELP),
    "any": BOOL("false (default): test cond once, after the last frame. true: a hit is the first frame at which cond holds; the rest of the sequence is not tried."),
    "tail_frames": INT("Frames to run after the window before/while testing (0 to 3600)."),
    "tail_input": STR("Controller 1 during the tail: 'movie' (default, what the branch has there) or one input held throughout."),
    "prune": STR("Give up on a sequence, and every sequence that starts the same, as soon as this holds (e.g. the player died)."),
    "maximize": STR("Rank hits by this expression, largest first."),
    "minimize": STR("Rank hits by this expression, smallest first."),
    "key": STR("Hits with the same key count as one (the best is kept). Default: the collected values."),
    "collect": {"type": "array", "description": "Up to 8 values to report per hit: an expression (evaluated at the hit), or {value, when} to sample it on the first frame where `when` holds.",
                "items": {"type": ["string", "object"]}},
    "max_sequences": INT("Stop after trying this many sequences."),
    "max_presses": INT("For long windows with few presses: only try sequences with at most this many presses. A press is press_frames frames in a row holding one "
                       "input of the segment; every other frame has the segment's idle input (the one with the fewest buttons, normally none). "
                       "60 frames of 8 inputs with at most 2 presses are 87 thousand sequences instead of 8^60."),
    "press_frames": INT("Frames each press is held (default 1). For games that only see a button held for several frames. A press stays inside its segment."),
    "threads": INT("Threads to use (default: all)."),
}

TOOLS = [
    ("load", "Load a ROM (mappers 0 NROM, 1 MMC1, 2 UxROM, 9 MMC2) and optionally a movie (FM2, or BizHawk BK2). Paths are relative to the pnes repo. Frame F always means: the state at the start of frame F, before its input is read.",
     {"rom": STR("ROM path"), "fm2": STR("Movie path: FM2 or BK2"), "threads": INT("Search threads (default: one per CPU)")}, ["rom"], t_load),
    ("status", "Where the session is: ROM, frame, branch, state hash.", {}, [], t_status),
    ("stats", "What has been emulated since the count began (when the server started, or at the last reset), on every thread: frames, master clocks, how long that is "
              "on a real NES, and what it took here. A small table, made to close a report with. Counting costs the searches nothing: every thread counts for itself "
              "and the sums are made when it is done.",
     {"reset": BOOL("Start the count again from zero after this reply")}, [], t_stats),
    ("seek", "Go to the start of a frame of the selected branch (interpreter, exact).", {"frame": INT("Frame number")}, ["frame"], t_seek),
    ("run_frame", "Run n whole frames forward on the interpreter (from mid-frame: finishes the current frame first, counted as one).", {"n": INT("Frames (default 1)")}, [], t_run_frame),
    ("step", "Execute up to n instructions on the interpreter. Stops early on a watch hit or at the end of the frame, never crosses a frame boundary.",
     {"n": INT("Instructions (default 1)"), "ignore_watches": BOOL("Do not stop on watches")}, [], t_step),
    ("run_until", "Run until something happens. expr: tested at every frame boundary, prev() is the frame before. pc: until that address is about to execute. watch: until any watch (watch_add) is hit. " + EXPR_HELP,
     {"expr": STR("Expression"), "pc": ADDR("Code address"), "bank": INT("With pc, on a banked cartridge: only while this PRG bank (16K, 8K on mapper 9) is mapped there"), "watch": BOOL("Stop on any watch"), "limit": INT("Give up after this many frames (default 3600)"),
      "fail": STR("With expr: stop as soon as this holds instead (e.g. the player died), and say so"), "fast": BOOL("With expr: run on the JIT, faster, same results")}, [], t_run_until),
    ("read_ram", "Hex dump of CPU memory: $0000-$07FF RAM, $6000-$7FFF cartridge RAM, $8000+ ROM. Registers read as 00.",
     {"addr": ADDR("First address"), "n": INT("Bytes (default 64)")}, [], t_read_ram),
    ("read_state", "CPU registers, next instruction, PPU registers and the sprites on screen.", {}, [], t_read_state),
    ("disasm", "Disassemble from an address (default: the program counter).", {"addr": ADDR("Address"), "n": INT("Instructions (default 16)")}, [], t_disasm),
    ("inputs", "The inputs of a branch over a range of frames. " + INPUT_HELP,
     {"from": INT("First frame (default: current)"), "n": INT("Frames (default 60, as many as the movie is long)"), "branch": INT("Branch (default: selected)")}, [], t_inputs),
    ("watch_add", "Watch an address range for reads, writes or execution. To find who writes an address: watch_add it, then run_until(watch=true).",
     {"addr": ADDR("First address"), "last": ADDR("Last address (default: the same)"), "kinds": STR("Any of r, w, x (default 'w')"),
      "bank": INT("Banked cartridges: for ROM addresses, only while this PRG bank (16K, 8K on mapper 9) is mapped there (default: any bank)")}, ["addr"], t_watch_add),
    ("watch_remove", "Remove one watch, or all without an id.", {"id": INT("Watch id")}, [], t_watch_remove),
    ("watch_list", "List watches.", {}, [], t_watch_list),
    ("branch_new", "Copy a branch to edit it. Branch 0 is the movie as loaded and is never changed.",
     {"from": INT("Branch to copy (default: selected)"), "select": BOOL("Select the new branch (default true)")}, [], t_branch_new),
    ("branch_select", "Switch branch, staying on the same frame number unless one is given.", {"branch": INT("Branch"), "frame": INT("Frame to go to")}, ["branch"], t_branch_select),
    ("branch_set_input", "Overwrite inputs of a branch from a frame on: one input per frame. " + INPUT_HELP,
     {"frame": INT("First frame"), "inputs": {"type": "array", "items": {"type": ["string", "integer"]}, "description": "Inputs, one per frame"},
      "repeat": INT("Repeat the list this many times"), "controller": INT("1 (default) or 2"), "branch": INT("Branch (default: selected)")}, ["frame", "inputs"], t_branch_set_input),
    ("branch_splice", "Delete and/or insert frames in a branch: `delete` frames are removed from `frame` on, then `insert` empty frames are put there, and every later input "
                      "(both controllers, resets) moves with them. To carry frames saved by a search through the rest of a movie: delete as many frames as were saved, right "
                      "after the improved stretch, then check with milestones that the movie still syncs. Fill inserted frames with branch_set_input.",
     {"frame": INT("First frame deleted / where frames are inserted"), "delete": INT("Frames to delete (default 0)"), "insert": INT("Empty frames to insert (default 0)"),
      "branch": INT("Branch (default: selected)")}, ["frame"], t_branch_splice),
    ("branch_list", "List branches and where each first differs from the movie.", {}, [], t_branch_list),
    ("branch_delete", "Delete a branch.", {"branch": INT("Branch")}, ["branch"], t_branch_delete),
    ("export_fm2", "Write a branch as an FM2 movie.", {"path": STR("Output path"), "branch": INT("Branch (default: selected)")}, ["path"], t_export_fm2),
    ("series", "Evaluate expressions at every frame boundary over a range of the selected branch. prev() is the frame before. " + EXPR_HELP,
     {"exprs": {"type": "array", "items": {"type": "string"}, "description": "1 to 16 expressions"}, "from": INT("First frame"), "to": INT("Last frame"),
      "step": INT("Sample every this many frames (default 1)"), "changes_only": BOOL("Leave out rows equal to the one before"),
      "fast": BOOL("Run on the JIT: much faster over long ranges, same results"),
      "live": BOOL("Start from the state the session is in, as it is (poked, or a state_load), instead of going to `from` on the branch: what a poke leads to. The session is left in that state")},
     ["exprs", "to"], t_series),
    ("search_estimate", "Size and duration of a search, measured: the search is run for 2 seconds and the rest extrapolated from how far it got. Same arguments as search_start. Drops the results of an earlier search.", SEARCH_PROPS, ["segments", "cond"], t_search_estimate),
    ("search_start", "Brute force inputs on the JIT, in the background, on all threads: every input sequence of the window is tried from the start frame. "
                     "Controller 2 and everything after the window follow the selected branch. Then search_status / search_results.", SEARCH_PROPS, ["segments", "cond"], t_search_start),
    ("search_status", "Progress of the search.", {"wait_seconds": P("number", "Wait up to this long for it to finish (max 60)")}, [], t_search_status),
    ("search_cancel", "Stop the search. What it found so far is kept.", {}, [], t_search_cancel),
    ("search_results", "Best hits of the finished (or cancelled) search: by objective, then earliest hit, then fewest presses. Each is replayed on the interpreter to confirm it.",
     {"n": INT("How many (default 20, max 1024: the search keeps that many distinct outcomes)"), "verify": BOOL("Replay on the interpreter (default true)")}, [], t_search_results),
    ("search_apply", "Put a search result in a new branch (copied from the branch the search started on).",
     {"index": INT("Result index (default 0)"), "select": BOOL("Select it and go to the hit frame (default true)")}, [], t_search_apply),
    ("screenshot", "The screen at the start of a frame, as an image.",
     {"frame": INT("Frame (default: current)"), "scale": INT("1 to 4 (default 2)"), "path": STR("Also save the PNG here")}, [], t_screenshot),
    ("poke", "Write a byte of RAM in the live state, to test a theory. Cheating: the state is dropped by the next seek and never ends up in a branch.",
     {"addr": ADDR("RAM address"), "value": {"type": ["integer", "string"], "description": "Byte"}}, ["addr", "value"], t_poke),
    ("coverage", "Which code runs over a range of frames of the selected branch (instruction by instruction, exact). With base_from/base_to: only code that never ran in the base range "
                 "(of base_branch, default the same branch) - a way to spot a frame range or a branch that does something new.",
     {"from": INT("First frame"), "to": INT("End frame (not included)"), "base_from": INT("Base range start"), "base_to": INT("Base range end (not included)"), "base_branch": INT("Base branch")},
     ["from", "to"], t_coverage),
    ("beam_search", "State space search on the JIT, for windows far too long to brute force: frame by frame, every kept state is tried with every input, states that are the same "
                    "(same key; default: identical RAM) are merged and the best `width` by the objective go on. With cond: finds the earliest frame at which it can hold. "
                    "Without: the best objective after max_frames. Runs on all threads and returns when done, at the latest after max_seconds; results are confirmed on the interpreter and are the same on any number of threads. prev() is the start state.",
     {"frame": INT("Start frame (default: current)"), "max_frames": INT("How far to look (default 60, max 3600)"),
      "buttons": STR("Every combination of these buttons each frame (left+right and up+down excluded unless exclude says otherwise)"),
      "always": STR("Buttons held in every input"), "exclude": {"type": "array", "items": {"type": "string"}, "description": "Combinations never pressed together"},
      "inputs": {"type": "array", "items": {"type": ["string", "integer"]}, "description": "Explicit inputs instead of buttons (at most 64)"},
      "cond": STR("Goal"), "maximize": STR("Objective, larger is better"), "minimize": STR("Objective, smaller is better"),
      "also": {"type": "array", "items": {"type": "object"}, "description": "Up to 8 more objectives, each {maximize: expression} or {minimize: expression}. The width is then shared: "
               "the best states by each objective are kept before any objective's second best, so a state that is good in one way is not pushed out by those that are good in "
               "another (near the enemy / room behind him / near the middle). Results are ranked the same way"},
      "results": INT("Results to return (default 16, max 1024)"),
      "live": BOOL("Start from the state the session is in, as it is (poked, or a state_load), not from a frame of the branch"),
      "prune": STR("Drop states where this holds"), "key": STR("States with the same key are the same state (default: all of RAM)"), "ignore": {"type": "array", "items": {"type": ["string", "integer"]}, "description": "RAM addresses or ranges left out of the default key, e.g. [\"$0A-$0C\", \"$200-$3FF\"]: bytes the game rewrites every frame without reading back (controller latches, sprite and name table buffers, sound) only make copies of the same state that use up the width"}, "bucket": STR("Share the width between groups of states: states with the same value form a bucket, and the best of every bucket is kept before any bucket's second best. Use it when the way to the goal first looks worse than the obvious states, e.g. s8(ram[$57])/4*64+ram[$CE]/4 for speed and height"),
      "width": INT("States kept per frame (default 512, max 262144; max_frames * width at most 64M)"), "max_emulated_frames": INT("Stop after this many frames (default: none, max_seconds is what ends it)"),
      "keep_movie_path": BOOL("Keep the branch's own path alive when the width would drop it (default true); the result says how it ranked either way"),
      "max_seconds": INT("Give up after this long and return the best so far (default 120, max 3600)"), "threads": INT("Threads (default: all)")}, [], t_beam_search),
    ("beam_apply", "Put a beam_search result in a new branch.", {"index": INT("Result index (default 0)"), "select": BOOL("Select it (default true)")}, [], t_beam_apply),
    ("glitch_hunt", "Glitch hunting: throw random input (each held for a random few frames) at the game from a frame, on the JIT, on all threads, for max_seconds. "
                    "It reports what the trials did that a baseline stretch of the selected branch never does, by what it is and the rarest first: every RAM address that took "
                    "a value it never has there (for an address of few values, a state: any other value; for one of many, an amount: outside what it spans), every place a frame "
                    "ended at that none does, a jam, a stack deeper or emptier than ever. For each: in how many trials, and the trial that got there in the fewest frames, "
                    "which glitch_apply puts in a branch cut at that frame. The most telling are replayed on the interpreter, which adds: code the baseline never ran, and "
                    "execution outside ROM. "
                    "It works blind, and better with a lead: keep is a condition (a state value, a position past a wall, a level number) and every trial it holds in is kept, "
                    "up to 1024, whatever else it did; watch limits what can be odd to the addresses that matter; ignore leaves out the ones that are noise. A first blind run "
                    "says which addresses are odd in most trials: look at what they are and pass the timers and counters as ignore in the next, which is what makes the rare "
                    "ones stand out. A wide baseline (the whole level, deaths included if you want those ignored) gives fewer, better findings, and is only gone through once: "
                    "later hunts with the same base_from and base_to start at once. There is nothing to size: it runs as many trials as fit in the time, every run with other "
                    "trials, and says whether a longer run is likely to find more.",
     {"frame": INT("Start frame (default: current)"), "trial_frames": INT("Frames per trial (default 120, max 3600)"),
      "max_seconds": INT("How long to run (default 120, max 3600). Start with the default: the result says whether more is worth it"),
      "buttons": STR("Every combination of these buttons (left+right, up+down excluded unless exclude says otherwise)"), "always": STR("Buttons held in every input"),
      "exclude": {"type": "array", "items": {"type": "string"}, "description": "Combinations never pressed together"},
      "inputs": {"type": "array", "items": {"type": ["string", "integer"]}, "description": "Explicit inputs instead of buttons (at most 64)"},
      "max_hold": INT("An input is held 1 to this many frames (default 8)"),
      "keep": STR("Keep every trial this holds in (up to 1024, the best by maximize/minimize, else the earliest), each cut at the first frame it held; the trial ends there. " + EXPR_HELP),
      "maximize": STR("With keep: order the kept trials by this expression at the frame keep held, largest first"),
      "minimize": STR("With keep: the same, smallest first"),
      "ignore": {"type": "array", "items": {"type": ["string", "integer"]},
                 "description": "RAM addresses and ranges that are never odd, e.g. [\"$0747\", \"$07F8-$07FA\"]: timers, counters, RNG, sound. Use it: what most trials do hides what few do"},
      "watch": {"type": "array", "items": {"type": ["string", "integer"]},
                "description": "The opposite: only these RAM addresses and ranges can be odd. For when it is known which ones matter (the player's state, position, the level)"},
      "base_from": INT("Baseline start (default: 3000 frames before the start)"), "base_to": INT("Baseline end, not included (default: 3000 frames after the trial)"),
      "prune": STR("End a trial when this holds (e.g. the player died): what it did before still counts"),
      "seed": INT("Only to run the trials of an earlier run again: the seed it reported (default: random)"), "trials": INT("Only with seed: stop after this many trials"),
      "threads": INT("Threads (default: all)")}, [], t_glitch_hunt),
    ("glitch_apply", "Put a glitch_hunt result (#index) in a new branch: the inputs of its trial from the start frame as far as the frame it is for, then what the branch had.",
     {"index": INT("Result index (default 0)"), "select": BOOL("Select it (default true)")}, [], t_glitch_apply),
    ("scan", "Local optimality scan: run the same small brute force search from every start frame in a range and report where some input beats what the selected branch does, "
             "measured by an expression a fixed number of frames later (window + tail; the tail follows the branch). One frame of all buttons = a sensitivity sweep. Confirmed on the interpreter.",
     {"from": INT("First start frame"), "to": INT("Last start frame"), "step": INT("Start frame step (default 1)"), "segments": SEGMENTS,
      "tail_frames": INT("Frames after the window before measuring"), "maximize": STR("Metric, larger is better"), "minimize": STR("Metric, smaller is better"),
      "max_presses": INT("As in search_start: at most this many presses, the other frames idle"),
      "press_frames": INT("As in search_start: frames each press is held (default 1)"),
      "time_limit": P("number", "Seconds before returning what it has (default 120)")}, ["from", "to", "segments"], t_scan),
    ("milestones", "Split table: the frame at which each expression first holds (looked for in order), per branch, with the difference to the first branch.",
     {"marks": {"type": "array", "items": {"type": "object"}, "description": "[{name, expr}, ...] in the order they happen"},
      "branches": {"type": "array", "items": {"type": "integer"}, "description": "Branches to compare (default: 0 and the selected one)"},
      "from": INT("Frame to start looking from (default 0)"), "fast": BOOL("Use the JIT: faster, same results")}, ["marks"], t_milestones),
    ("variants", "Try many small changes to a branch, one after the other, and say for each where the conditions then hold: the one tool for 'wait 0 to 8 frames here and see what "
                 "the rest of the movie does', 'which of these inputs works', 'what if this byte were different'. Every variant is the branch with a change at `frame`: "
                 "`delay` frames inserted there (the later inputs move), then one of the `inputs` alternatives written over what follows, then one of the `pokes` applied to "
                 "the state. All combinations are tried; the unchanged branch is tried first and is what the differences are against. The rest of the branch's inputs are "
                 "replayed as they are, on the interpreter. To see which luck a delay leads to, report the random number bytes.",
     {"frame": INT("Where the change is made"), "branch": INT("Branch (default: selected). It is not changed: variants are tried on a copy"),
      "delay": {"type": ["integer", "array"], "items": {"type": "integer"}, "description": "Frames to wait at `frame`: a number N tries 0 to N, a list tries those"},
      "delay_input": {"type": ["string", "integer"], "description": "The input held while waiting (default: nothing)"},
      "inputs": {"type": "array", "items": {"type": "array"}, "description": "Alternatives, each a list of inputs written from `frame` on (after the wait): [[\"R\",\"RA\"],[\"RA\",\"R\"]]"},
      "pokes": {"type": "array", "items": {"type": "object"}, "description": "Alternatives, each an object of address: byte written to RAM at `frame`: [{\"$51B\": 18}, {\"$51B\": 96}]. Cheating, as poke is: to learn what a state would be worth"},
      "cond": STR("What to wait for. " + EXPR_HELP), "marks": {"type": "array", "items": {"type": "object"}, "description": "Instead of cond: [{name, expr}, ...] waited for in order, as in milestones"},
      "fail": STR("A variant is over as soon as this holds (e.g. the player died)"), "limit": INT("Frames to wait for each condition (default 3600)"),
      "report": {"type": "array", "items": {"type": "string"}, "description": "Expressions to show for each variant, evaluated where it ended"},
      "keep_best": BOOL("Leave the best variant (earliest last condition) as a new branch"), "fast": BOOL("Replay on the JIT: faster, same results"),
      "max_seconds": P("number", "Stop trying after this long (default 120)")}, ["frame"], t_variants),
    ("seed_survey", "Which luck do these inputs work under? Replays a branch from `frame` with the random number generator's bytes set to other values there, and says for each "
                    "whether the conditions still hold and when. advance: the values the generator has 1 to N frames later on the branch (what arriving that much later gives, "
                    "for a generator that steps once a frame whatever happens). values: given. random: drawn. A stretch that passes under every seed needs no luck; one that passes "
                    "under few is where a change earlier in the movie breaks it.",
     {"frame": INT("Where the stretch starts: the bytes are set here"), "rng": {"type": "array", "items": {"type": ["string", "integer"]}, "description": "The generator's bytes: addresses or ranges, e.g. [\"$51A-$522\"]"},
      "advance": INT("Try the values of the next N frames (1 to 5000)"), "values": {"type": "array", "items": {"type": "string"}, "description": "Values to try, each as hex bytes: \"A5 01 ...\""},
      "random": INT("Try this many random values"), "seed": INT("Seed for random (default 1)"), "branch": INT("Branch (default: selected)"),
      "cond": STR("What to wait for. " + EXPR_HELP), "marks": {"type": "array", "items": {"type": "object"}, "description": "Instead of cond: [{name, expr}, ...] in order"},
      "fail": STR("A try is over as soon as this holds"), "limit": INT("Frames to wait for each condition (default 3600)"),
      "report": {"type": "array", "items": {"type": "string"}, "description": "Expressions to show for each seed, evaluated where it ended"},
      "fast": BOOL("Replay on the JIT"), "max_seconds": P("number", "Stop trying after this long (default 120)")}, ["frame", "rng"], t_seed_survey),
    ("resync", "Carry a change through the rest of a movie. The branch is made to do, from `frame` on, what the reference does from `ref_frame` on; then the reference's inputs are "
               "replayed segment by segment (a segment ends where a mark first holds). A segment that ends earlier than in the reference has the rest of its inputs cut, "
               "one that ends later gets a wait, so each segment's inputs start where the segment starts. It stops at the first segment whose end is not reached: that is the "
               "one that needs new inputs (luck, subpixels, a frame rule), and it says where it starts.",
     {"marks": {"type": "array", "items": {"type": "object"}, "description": "[{name, expr}, ...]: the end of each segment, in the order they happen (rooms, levels, phases)"},
      "cond": STR("Instead of marks: one condition, one segment"),
      "branch": INT("The branch to work on (default: selected). It is rewritten from `frame` on"), "ref": INT("The reference branch (default 0, the movie as loaded)"),
      "ref_frame": INT("Where the stretch to carry over starts in the reference (default 0)"), "frame": INT("Where that same point is in the branch (default: ref_frame)"),
      "slack": INT("Frames a segment may take longer than in the reference (default 120)"), "wait_input": {"type": ["string", "integer"], "description": "The input held in a wait that is added (default: the segment's last input, held on)"},
      "fail": STR("A segment is broken as soon as this holds"), "fast": BOOL("Replay on the JIT")}, [], t_resync),
    ("check_inputs", "Check the inputs of a branch against the rules of a category, without emulating: no_lr (left+right), no_ud (up+down), no_reset, no_pad2.",
     {"branch": INT("Branch (default: selected)"), "rules": {"type": "array", "items": {"type": "string"}, "description": "Rules (default [\"no_lr\", \"no_ud\"])"},
      "from": INT("First frame (default 0)"), "to": INT("Last frame (default: the last)")}, [], t_check_inputs),
    ("verify", "The check a result needs before it is believed: the movie is written out, read back and played from power-on on the interpreter. Says PASS or FAIL: the end "
               "condition holds, the marks hold in order, and the inputs break none of the rules.",
     {"end": STR("The end condition of the run. " + EXPR_HELP), "branch": INT("Branch (default: selected)"), "movie": STR("Instead of a branch: a movie file (FM2 or BK2) of the loaded ROM"),
      "marks": {"type": "array", "items": {"type": "object"}, "description": "[{name, expr}, ...] that have to hold on the way, in order"},
      "rules": {"type": "array", "items": {"type": "string"}, "description": "Input rules, as in check_inputs (default [\"no_lr\", \"no_ud\"])"},
      "past_end": INT("Frames to keep running after the last input (default 600)")}, ["end"], t_verify),
    ("movie_diff", "Compare the inputs of two movies, each a branch or a movie file: where they first differ, and how one is made out of the other (frames changed, removed, added). "
                   "With marks, also when each reaches them.",
     {"a": {"type": ["integer", "string"], "description": "A branch number or a movie path"}, "b": {"type": ["integer", "string"], "description": "A branch number or a movie path"},
      "marks": {"type": "array", "items": {"type": "object"}, "description": "[{name, expr}, ...] to time both against"}, "fast": BOOL("Find the marks on the JIT")}, ["a", "b"], t_movie_diff),
    ("state_save", "Keep the state the session is in under a name: the console exactly as it is, pokes included. Unlike a frame of a branch it can be gone back to after a poke, "
                   "so an experiment (poke, then run or search) can be repeated from the same start.",
     {"name": STR("Name: letters, digits, _ - .")}, ["name"], t_state_save),
    ("state_load", "Go back to a saved state. run_frame, run_until and step carry on from it with the branch's inputs; series and beam_search start from it with live=true.",
     {"name": STR("Name")}, ["name"], t_state_load),
    ("state_list", "The saved states.", {}, [], t_state_list),
    ("state_delete", "Delete a saved state, or all.", {"name": STR("Name"), "all": BOOL("Delete every state")}, [], t_state_delete),
    ("eval", "Evaluate expressions on the state the session is in, as it is (also after a poke). prev() is the state itself. " + EXPR_HELP,
     {"exprs": {"type": "array", "items": {"type": "string"}, "description": "Expressions"}}, ["exprs"], t_eval),
    ("verify_fceux", "Play a branch in FCEUX and compare its RAM with pnes at a few frames: the check outside pnes. Needs the FCEUX program (PNES_TAS_FCEUX in the server's "
                     "environment). FCEUX opens minimized, plays at full speed and closes by itself.",
     {"branch": INT("Branch (default: selected)"), "frames": {"type": "array", "items": {"type": "integer"}, "description": "Frames to compare at (default: 8 over the movie, the last being its end)"},
      "max_seconds": P("number", "Give FCEUX this long (default 300)")}, [], t_verify_fceux),
    ("open_gui", "Open a branch in the pnes window to watch it.", {"branch": INT("Branch (default: selected)")}, [], t_open_gui),
    ("play", "Open the pnes window for the user to play in, on the keyboard: rewind, save states, frame advance, and B to bookmark a frame with a note. "
             "From power-on, or from a frame of a branch. Returns at once; the user says when they are done. Then: bookmark_list, bookmark_import.",
     {"rom": STR("ROM path (default: the loaded ROM)"), "branch": INT("Start from this branch (default: selected, if frame is given)"),
      "frame": INT("Start from this frame of the branch (default: where the session is, if branch is given)")}, [], t_play),
    ("bookmark_list", "The bookmarks the user made in the pnes window for the loaded ROM: id, frame, note.", {}, [], t_bookmark_list),
    ("bookmark_import", "Make a branch out of each bookmark: the inputs that were played from power-on up to the bookmarked frame. Reports the branch and frame of each.",
     {"ids": {"type": "array", "items": {"type": "integer"}, "description": "Bookmark ids (default: all)"}}, [], t_bookmark_import),
    ("bookmark_delete", "Delete a bookmark, or all of the loaded ROM's.", {"id": INT("Bookmark id"), "all": BOOL("Delete every bookmark")}, [], t_bookmark_delete),
    ("label_set", "Name an address for this ROM (kept on disk). Labels work in expressions and wherever an address is expected.",
     {"name": STR("Label"), "addr": ADDR("Address"), "note": STR("What it is"), "delete": BOOL("Remove the label")}, ["name"], t_label_set),
    ("label_list", "List this ROM's labels.", {}, [], t_label_list),
    ("note_add", "Add a line to this ROM's logbook (kept on disk): findings, dead ends, ideas.", {"text": STR("The note"), "frame": INT("Frame it is about")}, ["text"], t_note_add),
    ("note_list", "Read the logbook.", {"n": INT("Latest n (default 50)"), "contains": STR("Only notes containing this")}, [], t_note_list),
    ("report_progress", "Post a short one-line update to the user's Activity tab. That tab is where they follow the run: the chat scrolls past, and what is not posted "
                        "here they do not see. Post one whenever there is something that would be worth a sentence to them: what you are about to try and why, what a "
                        "search or a measurement showed (also when it showed nothing), a fact about the game you pinned down, an idea you dropped, a change of plan. "
                        "While you are working that is one every few tool calls: not one for every call, and not only at the big milestones. "
                        "Captures a screenshot of the current NES frame automatically when screenshot=true (default).",
     {"kind": STR("One of: research, searching, progress, dead_end, verifying"),
      "message": STR("Single-line plain-English update (never mention internal branch numbers or MCP tool names)"),
      "branch": INT("Optional branch to capture the screenshot from (default: selected)"),
      "frame": INT("Optional frame to capture the screenshot at (default: current)"),
      "screenshot": BOOL("Capture and attach a NES screenshot (default: true when a ROM is loaded)")}, ["kind", "message"], t_report_progress),
    ("report_finding", "Post ONE finding, the moment it is proven: do not keep findings for the end. Proven means confirmed on the exact interpreter "
                       "(an input sequence, an improvement, a glitch that reproduces), established from the game's own code and RAM (a mechanic), or "
                       "tested thoroughly and ruled out (a dead end). Its replay movie and a screenshot are exported at once, so the user can play it "
                       "back in the Activity tab while you go on. Findings are grouped into passes: one reported after a pass was ended begins the next.",
     {"type": STR("One of: input_sequence, improvement, glitch, mechanic, dead_end"),
      "title": STR("A few plain-English words (no internal branch IDs or tool names)"),
      "description": STR("What it is and why it matters, in plain English"),
      "branch": INT("The branch that has it, so that its replay can be exported. Required for input_sequence and improvement"),
      "start_frame": INT("The frame to play it back from. Required for input_sequence and improvement"),
      "hit_frame": INT("The frame it happens at"),
      "frames_saved": INT("For an improvement: the frames it saves")}, ["type", "title", "description"], t_report_finding),
    ("end_pass", "End the pass: call it when what the user asked for is done, after its last finding was reported. It gives the pass its summary, "
                 "its report and, when the movie that was loaded was improved, the whole improved movie. The report is written by you and kept as it "
                 "is: it is the session's report.md. What the user asks for after that is a new pass, which begins by itself with its first finding "
                 "and is ended the same way.",
     {"summary": STR("Concise plain-English summary of what the pass accomplished and found (no internal branch IDs or tool names)"),
      "report": STR("The write-up of the whole pass, in Markdown, as long and as detailed as the work was: free text that you write, not a list made from "
                    "the findings. It is what the user reads afterwards and keeps, and nothing is added to it but a table of the files. Everything you "
                    "would say in the closing chat message belongs here, in full, and more: what was asked and how you went about it; every finding "
                    "with where it is, how it works, the inputs and the numbers; the half-findings, what looked promising and was not proven, and what "
                    "would settle it; every dead end with what was tried and why it fails; what you learned of the game (addresses, rules, timings); "
                    "what is left to try. Use tables wherever there are rows to compare: old against new splits, the frames each save gives, the "
                    "addresses and what they mean, the searches run with their size and outcome. Frames, addresses and inputs are welcome; internal "
                    "branch numbers and tool names are not. Headings from ### down"),
      "movie_branch": INT("The branch that has the whole movie as it now is, first frame to last, with every improvement in it. Required when the movie that was "
                          "loaded was improved in this pass: it is kept as a movie of its own, which the user plays against the original")},
     ["summary", "report"], t_end_pass),
]
HANDLERS = {name: fn for name, _, _, _, fn in TOOLS}
# Tools that leave everything as it was: the session where it is, nothing written. A client can run these unasked.
READ_ONLY = {"status", "read_ram", "read_state", "disasm", "inputs", "watch_list", "branch_list", "series", "search_status", "label_list", "note_list",
             "bookmark_list", "state_list", "eval", "check_inputs", "milestones", "coverage"}


def check_args(name, args):
    for tool, _, props, required, _ in TOOLS:
        if tool != name:
            continue
        for key in args:
            if key not in props:
                raise ToolError("%s has no argument %r (it takes: %s)" % (name, key, ", ".join(props) or "nothing"))
        for key in required:
            if key not in args:
                raise ToolError("%s needs %s" % (name, key))
        for key, value in args.items():
            want = props[key]["type"]
            want = want if isinstance(want, list) else [want]
            ok = {"integer": isinstance(value, int) and not isinstance(value, bool), "string": isinstance(value, str),
                  "boolean": isinstance(value, bool), "number": isinstance(value, (int, float)) and not isinstance(value, bool),
                  "array": isinstance(value, list), "object": isinstance(value, dict)}
            if not any(ok[w] for w in want):
                raise ToolError("%s: %s must be %s" % (name, key, " or ".join(want)))


def agent_session_id(meta):
    """The agent CLI's own id for the conversation a tool call is part of, from the _meta sent with the call: what
    its resume option takes. None if it sent none."""
    if not isinstance(meta, dict):
        return None
    found = meta.get("antigravity.google/root_conversation_id")  # Antigravity
    if isinstance(found, str) and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._:-]{0,127}", found):
        return found
    return None


def note_agent_session(meta):
    found = agent_session_id(meta)
    if AGENT_FILE and found and found != S.agent_session:
        S.agent_session = found
        atomic_write_json(AGENT_FILE, {"session_id": found, "updated_at": time.time()})


def read_json(path):
    try:
        with open(path) as f:
            data = json.load(f)
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def restore_session():
    """Carries on from the server that had this studio session before: its activity log, its count of what was
    emulated, and the ROM it had loaded (see reload_rom). The findings are read from their file whenever they are
    added to, so a pass that was going on goes on. The engine's own state, branches and watches and search results,
    went with that engine."""
    if not SESSION_DIR:
        return
    items = read_json(ACTIVITY_FILE).get("items")
    if isinstance(items, list):
        S.activity = [e for e in items if isinstance(e, dict) and isinstance(e.get("id"), int)]

    old = read_json(STATS_FILE)
    if old:
        def num(key, kind=float):
            value = old.get(key)
            return kind(value) if isinstance(value, (int, float)) and not isinstance(value, bool) else kind(0)

        for k in STAT_KEYS:
            S.stats_gone[k] = num(k, float if k.endswith("_seconds") else int)
        S.frame_clocks = num("frame_clocks", int)
        S.threads = num("threads", int)
        S.tool_calls = num("tool_calls", int)
        S.tool_seconds = num("tool_seconds")
        S.last_tool = old.get("last_tool") if isinstance(old.get("last_tool"), str) else ""
        S.history = [h for h in old.get("history") or [] if isinstance(h, dict)]
        # The count runs for as long as the session was open: not for the time it was closed.
        S.stats_since = time.time() - max(0.0, num("updated_at") - num("stats_since"))
        # A server that was killed in the middle of a tool left it written down as still running.
        old.update(active_tool="", active_since=0.0, stats_since=S.stats_since, updated_at=time.time())
        atomic_write_json(STATS_FILE, old)
    if LIVE_STATS_FILE and os.path.exists(LIVE_STATS_FILE):
        atomic_write_json(LIVE_STATS_FILE, {"active": False})  # and so did an engine killed in the middle of a search

    state = read_json(STATE_FILE)
    if isinstance(state.get("rom"), str) and state["rom"]:
        S.reload = {"rom": state["rom"]}
        if isinstance(state.get("fm2"), str) and state["fm2"]:
            S.reload["fm2"] = state["fm2"]
        if isinstance(state.get("threads"), int) and not isinstance(state.get("threads"), bool):
            S.reload["threads"] = state["threads"]


def reload_rom():
    """Before the first tool of a server that took over a session: loads what the one before it had loaded, so
    that the agent, which knows nothing of the restart, is not told there is no ROM. Returns what to tell it."""
    if not S.reload:
        return ""
    args, S.reload = S.reload, None
    what = args["rom"] + (" with %s" % args["fm2"] if args.get("fm2") else "")
    try:
        t_load(args)
    except (ToolError, OSError, KeyError) as e:
        return ("Note: the pnes engine was restarted since this session was last used, and %s could not be loaded again (%s). "
                "Call load. Branches, watches and search results from before are gone." % (what, e))
    return ("Note: the pnes engine was restarted since this session was last used. %s was loaded again, at its first frame: "
            "branches, watches and search results from before are gone. Labels and bookmarks are kept." % what)


def stop_on_signal(signum, frame):
    S.engine.kill()
    os._exit(128 + signum)


def handle(msg):
    method = msg.get("method")
    if method == "initialize":
        return {"protocolVersion": (msg.get("params") or {}).get("protocolVersion", "2024-11-05"),
                "capabilities": {"tools": {}}, "serverInfo": {"name": "pnes-tas", "version": "1.0"},
                "instructions": "TAS tooling for the pnes NES emulator. load a ROM and movie first. Interactive tools are exact (interpreter); "
                                "searches run on the JIT and their results are confirmed on the interpreter." + (
                                    " This is a pnes-studio session, and everything it writes goes in its directory. What is for the user goes "
                                    "with its findings, %s: a path given to a tool that writes a file is relative to that, and files of your own "
                                    "go there too. Nothing of the session is written anywhere else. The user follows the run in the Activity "
                                    "tab: post to it with report_progress as you go." % os.path.abspath(FINDINGS_DIR)
                                    if SESSION_DIR else "")}
    if method == "ping":
        return {}
    if method == "tools/list":
        return {"tools": [dict({"name": n, "description": d, "inputSchema": {"type": "object", "properties": p, "required": r}},
                               **({"annotations": {"readOnlyHint": True}} if n in READ_ONLY else {})) for n, d, p, r, _ in TOOLS]}
    if method == "tools/call":
        params = msg.get("params") or {}
        name = params.get("name")
        args = params.get("arguments") or {}
        if name not in HANDLERS:
            raise RpcError("unknown tool %r" % (name,))
        note_agent_session(params.get("_meta"))
        note = ""
        began = time.time()
        prev_now = S.stats_now()
        prev_frames = prev_now["search_frames"] + prev_now["session_frames"]
        if name != "stats":
            S.write_stats(active_tool=name, active_since=began)
        try:
            if not isinstance(args, dict):
                raise ToolError("arguments must be an object")
            check_args(name, args)
            if name == "load":
                S.reload = None  # the agent is seeing to it
            note = reload_rom()
            out = HANDLERS[name](args)
        except ToolError as e:
            return {"content": [{"type": "text", "text": "%sError: %s" % (note + "\n\n" if note else "", e)}], "isError": True}
        finally:
            if name != "stats":
                elapsed = time.time() - began
                S.tool_calls += 1
                S.tool_seconds += elapsed
                try:
                    S.read_stats()  # while the engine is there to ask: its count dies with it
                except ToolError:
                    pass
                cur_now = S.stats_now()
                cur_frames = cur_now["search_frames"] + cur_now["session_frames"]
                S.write_stats(active_tool=None, last_tool=name, delta_frames=max(0, cur_frames - prev_frames), delta_seconds=elapsed, record=True)
        if isinstance(out, str):
            out = [{"type": "text", "text": out}]
        if note:
            out = [{"type": "text", "text": note}] + list(out)
        return {"content": out}
    raise RpcError("unknown method %r" % (method,))


def main():
    # Told to stop, as a client does on its way out: the engine goes first. Left alone it would finish its search.
    for name in ("SIGTERM", "SIGHUP"):
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), stop_on_signal)
    restore_session()
    out = sys.stdout
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
            if not isinstance(msg, dict):
                raise ValueError
        except ValueError:
            out.write(json.dumps({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "parse error"}}) + "\n")
            out.flush()
            continue
        if "id" not in msg:
            continue
        try:
            reply = {"jsonrpc": "2.0", "id": msg["id"], "result": handle(msg)}
        except RpcError as e:
            reply = {"jsonrpc": "2.0", "id": msg["id"], "error": {"code": -32601, "message": str(e)}}
        except Exception as e:
            reply = {"jsonrpc": "2.0", "id": msg["id"], "error": {"code": -32603, "message": "%s: %s" % (type(e).__name__, e)}}
        out.write(json.dumps(reply) + "\n")
        out.flush()
    S.engine.stop()


if __name__ == "__main__":
    main()
