#!/usr/bin/env python3
#
# Region graph viewer. Reads the JSON written by `pnes <rom> --graphs <dir>` (stats=yes builds)
# and writes <dir>/index.html plus one self-contained HTML page per graph (cytoscape.js +
# dagre from a CDN, no installs needed). Python stdlib only.
#
#   python tools/graphview.py <dir>
#
# Views:
#   merged - one node per address (callee clones folded together, with a clone count)
#   full   - one node per (address, call context), only offered for smaller graphs
#
import glob
import html
import json
import os
import sys

FULL_VIEW_MAX_NODES = 1500

VERDICT_COLORS = {
    "collapsible": "#2e9d4f",
    "guard": "#e08a00",
    "no": "#d0312d",
    "no_return": "#8a8a8a",
    "unknown": "#8a8a8a",
}

PAGE = r"""<!doctype html>
<html><head><meta charset="utf-8"><title>%(title)s</title>
<script src="https://cdnjs.cloudflare.com/ajax/libs/cytoscape/3.28.1/cytoscape.min.js"></script>
<script src="https://cdnjs.cloudflare.com/ajax/libs/dagre/0.8.5/dagre.min.js"></script>
<script src="https://unpkg.com/cytoscape-dagre@2.5.0/cytoscape-dagre.js"></script>
<style>
  body { margin: 0; font: 13px system-ui, sans-serif; display: flex; height: 100vh; }
  #cy { flex: 1; background: #fafafa; }
  #side { width: 380px; overflow: auto; padding: 10px 14px; border-left: 1px solid #ddd; background: #fff; }
  pre { font: 12px Consolas, monospace; background: #f4f4f4; padding: 6px; white-space: pre-wrap; }
  h2 { font-size: 15px; margin: 4px 0 8px; }
  .k { color: #666; }
  button { margin: 2px 4px 8px 0; }
  .legend span { display: inline-block; width: 10px; height: 10px; margin: 0 4px 0 10px; border-radius: 2px; }
</style></head>
<body>
<div id="cy"></div>
<div id="side">
  <h2>%(title)s</h2>
  <div class="k">%(subtitle)s</div>
  <div>%(buttons)s</div>
  <div class="legend">calls:
    <span style="background:#2e9d4f"></span>collapsible
    <span style="background:#e08a00"></span>guard
    <span style="background:#d0312d"></span>no
    <span style="background:#8a8a8a"></span>no return
  </div>
  <p class="k">edges: taken solid blue, fall-through solid gray, jump solid black, call dashed (colored by verdict), return dotted. Red boxes: paths leaving the graph. Click a node for its code.</p>
  <div id="info">Click a node.</div>
</div>
<script>
const VIEWS = %(views)s;
let cy = null;
function show(name) {
  const v = VIEWS[name];
  if (cy) cy.destroy();
  cy = cytoscape({
    container: document.getElementById('cy'),
    elements: v.elements,
    wheelSensitivity: 0.25,
    layout: { name: 'dagre', rankDir: 'TB', nodeSep: 18, rankSep: 40, edgeSep: 6 },
    style: [
      { selector: 'node', style: { 'shape': 'round-rectangle', 'label': 'data(label)', 'font-size': 10,
          'text-valign': 'center', 'text-halign': 'center', 'text-wrap': 'wrap',
          'width': 'label', 'height': 'label', 'padding': 6, 'background-color': 'data(color)',
          'border-width': 1, 'border-color': '#555', 'color': '#111' } },
      { selector: 'node.entry', style: { 'border-width': 3, 'border-color': '#000' } },
      { selector: 'node.end', style: { 'background-color': '#ffdddd', 'border-color': '#d0312d', 'shape': 'rectangle', 'color': '#a00' } },
      { selector: 'edge', style: { 'width': 1.3, 'curve-style': 'bezier', 'target-arrow-shape': 'triangle',
          'arrow-scale': 0.8, 'line-color': '#999', 'target-arrow-color': '#999' } },
      { selector: 'edge.taken', style: { 'line-color': '#3a6fd8', 'target-arrow-color': '#3a6fd8' } },
      { selector: 'edge.jump', style: { 'line-color': '#222', 'target-arrow-color': '#222' } },
      { selector: 'edge.call', style: { 'line-style': 'dashed', 'width': 2, 'line-color': 'data(color)', 'target-arrow-color': 'data(color)' } },
      { selector: 'edge.return', style: { 'line-style': 'dotted', 'line-color': '#777', 'target-arrow-color': '#777' } },
      { selector: 'edge.toend', style: { 'line-color': '#d0312d', 'target-arrow-color': '#d0312d' } },
      { selector: ':selected', style: { 'border-width': 3, 'border-color': '#f0f' } },
    ],
  });
  cy.on('tap', 'node', e => {
    const d = e.target.data();
    document.getElementById('info').innerHTML = d.info || '';
  });
}
show('%(default_view)s');
</script>
</body></html>
"""

INDEX = r"""<!doctype html>
<html><head><meta charset="utf-8"><title>pnes region graphs</title>
<style>
  body { font: 14px system-ui, sans-serif; margin: 24px; }
  table { border-collapse: collapse; }
  td, th { padding: 4px 12px; border-bottom: 1px solid #ddd; text-align: right; }
  td:first-child, th:first-child { text-align: left; }
  pre { background: #f4f4f4; padding: 10px; }
</style></head><body>
<h1>pnes region graphs</h1>
<table>
<tr><th>graph</th><th>entry</th><th>nodes</th><th>addresses</th><th>guest instrs</th><th>calls</th>
<th>collapsible</th><th>guard</th><th>no</th><th>no return</th><th>path ends</th></tr>
%(rows)s
</table>
<h2>summary.txt</h2>
<pre>%(summary)s</pre>
</body></html>
"""


def heat(count, max_count):
    # Clones of the same address: more clones, warmer.
    if max_count <= 1:
        return "#cfe3ff"
    t = (count - 1) / (max_count - 1)
    r = int(0xcf + t * (0xff - 0xcf))
    g = int(0xe3 - t * (0xe3 - 0xb0))
    b = int(0xff - t * (0xff - 0x60))
    return "#%02x%02x%02x" % (r, g, b)


def node_info(nodes, g, ctx_list):
    first = nodes[0]
    lines = "\n".join(html.escape(l) for l in first["disasm"])
    flags = [f for f in ("txs", "page1_write", "pointer_store") if first.get(f)]
    ctxs = ", ".join(str(n["ctx"]) for n in nodes[:40]) + (" ..." if len(nodes) > 40 else "")
    sp = sorted(set(n["sp_in"] for n in nodes if n["sp_in"] != -9999))
    live = "".join(f for f in "NVZC" if any(f in n.get("live_in", "") for n in nodes))
    return ("<b>$%s - $%s</b> (bank %d)<br>%d instructions, ends with <b>%s</b><br>"
            "contexts: %s<br>stack offset at entry: %s<br>flags live at entry: %s<br>%s<pre>%s</pre>") % (
        first["addr"], first["last"], first["bank"], first["instrs"], first["term"],
        ctxs, sp if sp else "-", live if live else "-",
        ("flags: " + ", ".join(flags) + "<br>") if flags else "", lines)


def build_views(g):
    nodes = g["nodes"]
    calls_by_ctx = {c["callee_ctx"]: c for c in g["calls"]}
    entry_ids = {0}

    def call_color(target_node):
        c = calls_by_ctx.get(target_node["ctx"])
        return VERDICT_COLORS.get(c["verdict"] if c else "unknown", "#8a8a8a")

    views = {}

    # merged: one node per (bank, address)
    groups = {}
    for n in nodes:
        groups.setdefault((n["bank"], n["addr"]), []).append(n)
    key_of = {n["id"]: "a_%d_%s" % (n["bank"], n["addr"]) for n in nodes}
    max_clones = max((len(v) for v in groups.values()), default=1)
    elements = []
    for (bank, addr), members in groups.items():
        k = "a_%d_%s" % (bank, addr)
        label = "$%s  %d\n%s" % (addr, members[0]["instrs"], members[0]["term"])
        if len(members) > 1:
            label += "  x%d" % len(members)
        classes = "entry" if any(m["id"] in entry_ids for m in members) else ""
        elements.append({"data": {"id": k, "label": label, "color": heat(len(members), max_clones),
                                  "info": node_info(members, g, None)}, "classes": classes})
    seen = set()
    for e in g["edges"]:
        a, b = key_of[e["from"]], key_of[e["to"]]
        sig = (a, b, e["kind"])
        if sig in seen:
            continue
        seen.add(sig)
        data = {"id": "e%d" % len(seen), "source": a, "target": b}
        if e["kind"] == "call":
            data["color"] = call_color(nodes[e["to"]])
        elements.append({"data": data, "classes": e["kind"]})
    end_seen = set()
    for x in g["ends"]:
        a = key_of[x["from"]]
        sig = (a, x["reason"])
        if sig in end_seen:
            continue
        end_seen.add(sig)
        eid = "end_%d" % len(end_seen)
        elements.append({"data": {"id": eid, "label": x["reason"], "color": "#ffdddd",
                                  "info": "path leaves the graph: <b>%s</b> (%s)" % (x["reason"], x["kind"])},
                         "classes": "end"})
        elements.append({"data": {"id": eid + "_e", "source": a, "target": eid}, "classes": "toend"})
    views["merged"] = {"elements": elements}

    # full: one node per (address, context)
    if len(nodes) <= FULL_VIEW_MAX_NODES:
        elements = []
        for n in nodes:
            label = "$%s  %d\n%s  c%d" % (n["addr"], n["instrs"], n["term"], n["ctx"])
            elements.append({"data": {"id": "n%d" % n["id"], "label": label, "color": "#cfe3ff",
                                      "info": node_info([n], g, None)},
                             "classes": "entry" if n["id"] in entry_ids else ""})
        for i, e in enumerate(g["edges"]):
            data = {"id": "fe%d" % i, "source": "n%d" % e["from"], "target": "n%d" % e["to"]}
            if e["kind"] == "call":
                data["color"] = call_color(nodes[e["to"]])
            elements.append({"data": data, "classes": e["kind"]})
        for i, x in enumerate(g["ends"]):
            eid = "fend_%d" % i
            elements.append({"data": {"id": eid, "label": x["reason"], "color": "#ffdddd",
                                      "info": "path leaves the graph: <b>%s</b>" % x["reason"]}, "classes": "end"})
            elements.append({"data": {"id": eid + "_e", "source": "n%d" % x["from"], "target": eid}, "classes": "toend"})
        views["full"] = {"elements": elements}

    return views


def main():
    if len(sys.argv) < 2:
        print("usage: graphview.py <dir>")
        return 1
    outdir = sys.argv[1]
    rows = []
    for path in sorted(glob.glob(os.path.join(outdir, "graph_*.json"))):
        with open(path, "r", encoding="utf-8") as f:
            g = json.load(f)
        views = build_views(g)
        base = os.path.splitext(os.path.basename(path))[0]
        verdicts = {}
        for c in g["calls"]:
            verdicts[c["verdict"]] = verdicts.get(c["verdict"], 0) + 1
        ends = {}
        for x in g["ends"]:
            ends[x["reason"]] = ends.get(x["reason"], 0) + 1
        addresses = len({(n["bank"], n["addr"]) for n in g["nodes"]})
        subtitle = "entry $%s, bank %d: %d nodes (%d addresses), %d guest instructions, %d calls" % (
            g["entry"], g["bank"], len(g["nodes"]), addresses, g["total_instrs"], len(g["calls"]))
        buttons = " ".join('<button onclick="show(\'%s\')">%s view</button>' % (v, v) for v in views)
        page = PAGE % {
            "title": html.escape("%s ($%s)" % (g["name"], g["entry"])),
            "subtitle": html.escape(subtitle),
            "buttons": buttons,
            "views": json.dumps(views),
            "default_view": "merged",
        }
        with open(os.path.join(outdir, base + ".html"), "w", encoding="utf-8") as f:
            f.write(page)
        rows.append("<tr><td><a href=\"%s.html\">%s</a></td><td>$%s</td><td>%d</td><td>%d</td><td>%d</td><td>%d</td>"
                    "<td>%d</td><td>%d</td><td>%d</td><td>%d</td><td>%s</td></tr>" % (
                        base, html.escape(g["name"]), g["entry"], len(g["nodes"]), addresses, g["total_instrs"],
                        len(g["calls"]), verdicts.get("collapsible", 0), verdicts.get("guard", 0),
                        verdicts.get("no", 0), verdicts.get("no_return", 0),
                        html.escape(", ".join("%s=%d" % kv for kv in sorted(ends.items())))))
        print("wrote %s.html" % base)

    summary = ""
    sp = os.path.join(outdir, "summary.txt")
    if os.path.exists(sp):
        with open(sp, "r", encoding="utf-8") as f:
            summary = f.read()
    with open(os.path.join(outdir, "index.html"), "w", encoding="utf-8") as f:
        f.write(INDEX % {"rows": "\n".join(rows), "summary": html.escape(summary)})
    print("wrote index.html")
    return 0


if __name__ == "__main__":
    sys.exit(main())
