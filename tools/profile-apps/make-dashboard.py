#!/usr/bin/env python3
"""Write tools/bench-stack/grafana/provisioning/dashboards/curry-profile.json.

The dashboard reads the `curry_profile` measurement that tools/profile-apps
sends (see tools/profile-apps/profile-app.scm and run.sh). Keeping the panels
in this file keeps the Flux queries readable; the JSON is generated from it.
"""
import json, os, sys

DS = {"type": "influxdb", "uid": "P951FEA4DE68E13C5"}   # same uid as curry-bench.json
BASE = ('from(bucket: "benchmarks")\n'
        '  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)\n'
        '  |> filter(fn: (r) => r._measurement == "curry_profile" and r.app =~ /^${app:regex}$/)\n')

def q(body): return BASE + body

PANELS = []
_id = [0]
def panel(kind, title, desc, x, y, w, h, query, options=None, defaults=None, overrides=None, extra=None):
    _id[0] += 1
    p = {"id": _id[0], "type": kind, "title": title, "description": desc, "datasource": DS,
         "gridPos": {"x": x, "y": y, "w": w, "h": h},
         "targets": [{"refId": "A", "datasource": DS, "query": query}],
         "options": options or {},
         "fieldConfig": {"defaults": defaults or {}, "overrides": overrides or []}}
    if extra: p.update(extra)
    PANELS.append(p)

def row(title, y):
    _id[0] += 1
    PANELS.append({"id": _id[0], "type": "row", "title": title, "collapsed": False,
                   "gridPos": {"x": 0, "y": y, "w": 24, "h": 1}})

TS = {"legend": {"displayMode": "list", "placement": "bottom"}, "tooltip": {"mode": "multi", "sort": "desc"}}
def ts_defaults(unit, extra_custom=None):
    c = {"lineWidth": 1, "fillOpacity": 12, "showPoints": "never", "spanNulls": True}
    c.update(extra_custom or {})
    return {"unit": unit, "custom": c}

# ---- row 1: is the process busy, and is the frame rate holding? -------------------
row("Is the process busy, and does the timer keep up?", 0)
panel("timeseries", "CPU of the whole process (%)",
      "100 is one core. The sampler cannot tell idle from native work, so this tells them apart: "
      "an app that draws 60 frames a second and sits at 20% is waiting, one at 90% is not.",
      0, 1, 8, 8,
      q('  |> filter(fn: (r) => r.event == "process" and r._field == "cpu_pct")\n'
        '  |> keep(columns: ["_time", "_value", "app"])'),
      TS, ts_defaults("percent"))
panel("timeseries", "Timer ticks per second",
      "How many times the 16 ms timer fired in the last second. 62 is the most it can do. "
      "Below that, the event loop was busy when the timer was due.",
      8, 1, 8, 8,
      q('  |> filter(fn: (r) => r.event == "total" and r._field == "ticks")\n'
        '  |> keep(columns: ["_time", "_value", "app"])'),
      TS, ts_defaults("none"))
panel("timeseries", "Resident memory",
      "Resident set size of the process, read with ps once a second.",
      16, 1, 8, 8,
      q('  |> filter(fn: (r) => r.event == "process" and r._field == "rss_kb")\n'
        '  |> keep(columns: ["_time", "_value", "app"])'),
      TS, ts_defaults("kbytes"))

# ---- row 2: what the Scheme sampler saw -------------------------------------------
row("What the sampler saw (Scheme frames only)", 9)
SCHEME_SHARE = (
    'a = from(bucket: "benchmarks")\n'
    '  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)\n'
    '  |> filter(fn: (r) => r._measurement == "curry_profile" and r.app =~ /^${app:regex}$/ and r.event == "proc" and r._field == "self" and r.proc != "<toplevel>")\n'
    '  |> group(columns: ["app"]) |> sum() |> map(fn: (r) => ({app: r.app, scheme: float(v: r._value)}))\n'
    'b = from(bucket: "benchmarks")\n'
    '  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)\n'
    '  |> filter(fn: (r) => r._measurement == "curry_profile" and r.app =~ /^${app:regex}$/ and r.event == "total" and r._field == "samples")\n'
    '  |> group(columns: ["app"]) |> sum() |> map(fn: (r) => ({app: r.app, total: float(v: r._value)}))\n'
    'join(tables: {a: a, b: b}, on: ["app"])\n'
    '  |> map(fn: (r) => ({app: r.app, _value: r.scheme / r.total * 100.0}))\n'
    '  |> group()')
panel("bargauge", "Samples in Scheme code, not in the event loop (%)",
      "Share of samples whose innermost frame is a Scheme procedure other than <toplevel>. "
      "<toplevel> is where a Qt program waits in run-event-loop and where Qt and the GPU driver run, so a small "
      "number here means Scheme code is not what to speed up.",
      0, 10, 8, 8, SCHEME_SHARE,
      {"orientation": "horizontal", "displayMode": "gradient", "showUnfilled": True,
       "reduceOptions": {"calcs": ["lastNotNull"], "fields": "/^_value$/", "values": False}},
      {"unit": "percent", "min": 0, "max": 100, "decimals": 1,
       "thresholds": {"mode": "absolute", "steps": [{"color": "green", "value": None}, {"color": "yellow", "value": 10}, {"color": "red", "value": 30}]}})
panel("bargauge", "Busiest Scheme procedures (self samples)",
      "Samples where the procedure was the innermost frame, summed over the time range. <toplevel> is left out. "
      "A sample is 2 ms of one thread.",
      8, 10, 16, 8,
      q('  |> filter(fn: (r) => r.event == "proc" and r._field == "self" and r.proc != "<toplevel>")\n'
        '  |> group(columns: ["proc"]) |> sum()\n'
        '  |> group() |> sort(columns: ["_value"], desc: true) |> limit(n: 12)\n'
        '  |> keep(columns: ["proc", "_value"])'),
      {"orientation": "horizontal", "displayMode": "gradient", "showUnfilled": True,
       "reduceOptions": {"calcs": ["lastNotNull"], "fields": "/^_value$/", "values": True}},
      {"unit": "none", "min": 0, "color": {"mode": "continuous-BlYlRd"}})
panel("timeseries", "Self samples per second, by procedure",
      "Which procedures were running when. A burst at the start is the program starting up; flat lines are steady state.",
      0, 18, 24, 9,
      q('  |> filter(fn: (r) => r.event == "proc" and r._field == "self" and r.proc != "<toplevel>")\n'
        '  |> group(columns: ["proc"])\n'
        '  |> aggregateWindow(every: 2s, fn: sum, createEmpty: false)\n'
        '  |> keep(columns: ["_time", "_value", "proc"])'),
      TS, ts_defaults("none", {"stacking": {"mode": "normal", "group": "A"}, "fillOpacity": 40}))
panel("table", "All procedures: self and inclusive samples",
      "Inclusive counts a procedure's callees too. Self is only the procedure's own frame. "
      "Named let loops that share a name share a row.",
      0, 27, 24, 10,
      q('  |> filter(fn: (r) => r.event == "proc" and (r._field == "self" or r._field == "incl"))\n'
        '  |> group(columns: ["app", "proc", "_field"]) |> sum()\n'
        '  |> pivot(rowKey: ["app", "proc"], columnKey: ["_field"], valueColumn: "_value")\n'
        '  |> group() |> sort(columns: ["incl"], desc: true) |> limit(n: 40)\n'
        '  |> keep(columns: ["app", "proc", "self", "incl"])'),
      {"showHeader": True, "footer": {"show": False}, "sortBy": [{"displayName": "incl", "desc": True}]},
      {"custom": {"align": "left"}})

dash = {
    "uid": "curry-profile-01", "title": "Curry Profile", "tags": ["curry", "profile"],
    "description": "Sampling-profiler reports and process CPU/memory from tools/profile-apps, one run per app label.",
    "schemaVersion": 38, "version": 1, "editable": True, "graphTooltip": 1,
    "refresh": "5s", "time": {"from": "now-15m", "to": "now"}, "timezone": "browser",
    "annotations": {"list": []}, "links": [],
    "templating": {"list": [{
        "name": "app", "label": "App / run", "type": "query", "datasource": DS,
        "query": 'import "influxdata/influxdb/schema"\nschema.tagValues(bucket: "benchmarks", tag: "app", predicate: (r) => r._measurement == "curry_profile", start: -30d)',
        "refresh": 2, "multi": True, "includeAll": True, "current": {"selected": True, "text": "All", "value": "$__all"},
        "sort": 1}]},
    "panels": PANELS,
}
out = os.path.join(os.path.dirname(__file__), "..", "bench-stack", "grafana", "provisioning", "dashboards", "curry-profile.json")
with open(out, "w") as f:
    json.dump(dash, f, indent=2); f.write("\n")
print("wrote", os.path.normpath(out), len(PANELS), "panels")
