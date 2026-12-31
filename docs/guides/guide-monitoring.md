# Monitoring Curry programs: GC instrumentation, benchmarks, and live dashboards

This guide covers how to measure GC behaviour in your own code, run the real-time
monitoring stack, extend Grafana with your own panels, and run the entire stack
without Docker using Apple's native container runtime.

For the field-level reference — every `(gc-stats)` key, every MQTT field, every
Grafana panel — see [`docs/reference/benchmarking.md`](../reference/benchmarking.md).
For the profiling API see [`docs/reference/profiling.md`](../reference/profiling.md).

---

## Prerequisites

### Curry build

`(gc-stats)` and `(gc-stats-reset!)` are always available — no build flags needed.

The MQTT telemetry pipeline (Parts 2–5) requires Curry to be built with MQTT support:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_MODULE_MQTT=ON
cmake --build build -j$(sysctl -n hw.logicalcpu)   # macOS
# cmake --build build -j$(nproc)                    # Linux
```

If `BUILD_MODULE_MQTT=OFF`, the benchmark suites still run and print JSON to
stderr — MQTT publishing is silently skipped, and the Grafana stack receives
nothing.

### Monitoring stack — Docker Compose path (Part 2, Option A)

- [Docker Desktop](https://www.docker.com/products/docker-desktop/) (macOS / Windows / Linux), or Docker Engine + the Compose plugin on Linux.
- Ports 1883, 3000, and 8086 must be free on localhost.

Verify:

```bash
docker compose version   # should print Compose version 2.x or later
```

### Monitoring stack — Apple Containers path (Part 2, Option B)

- macOS 26 or later, Apple Silicon.
- The `container` CLI (ships with Xcode Command Line Tools for macOS 26):

```bash
xcode-select --install   # if not already installed
container version        # should print the runtime version
```

- Ports 1883, 3000, and 8086 must be free on localhost.
- The containers reach each other by IP address. The name
  `host.containers.internal` does not resolve on every machine, so this guide
  does not use it: Step 5 shows how to read each container's address.

### Optional tools

| Tool | Used for | Install |
|------|----------|---------|
| `mosquitto_sub` | Subscribe to raw MQTT events for debugging | `brew install mosquitto` |
| `jq` | Pretty-print JSON from `mosquitto_sub` | `brew install jq` |
| `curl` | Query InfluxDB schema directly (Part 5) | Ships with macOS |

---

## Part 1 — Measuring GC behaviour in your own code

### The `(gc-stats)` primitive

`(gc-stats)` returns a snapshot of the current GC counters as an association list.
`(gc-stats-reset!)` zeros them so consecutive runs can be compared cleanly.
The full list of keys is in [gc.md](../reference/gc.md#gc-stats); times are in
nanoseconds.

```scheme
;; Measure GC activity around any expression
(gc-stats-reset!)

(let loop ((i 1000000))
  (when (> i 0)
    (make-vector 16 i)       ; about 136 bytes per iteration, 136 MB in all
    (loop (- i 1))))

(let ((s (gc-stats)))
  (display "collections    : ") (display (cdr (assq 'major-count s))) (newline)
  (display "longest pause  : ") (display (quotient (cdr (assq 'stw-max-ns s)) 1000))
  (display " µs") (newline)
  (display "heap bytes     : ") (display (cdr (assq 'heap-size s))) (newline))
```

curry has one collector, its own (since 2.0; the 1.x releases used Boehm GC).
It is a stop-the-world, non-generational mark-sweep collector, so every
collection is a whole collection: `major-count` counts them, and the
`stw-` keys give the pauses every thread sees, today one per collection.

### Reading the pause ring

The `stw-ring-ns` field is a vector of the last 1024 stop-the-world pause times
in nanoseconds (oldest first). Use it to compute percentiles without retaining
the full history:

```scheme
(define (percentile vec p)
  (let* ((sorted (list-sort < (vector->list vec)))
         (n      (length sorted))
         (idx    (exact (floor (* p (- n 1))))))
    (if (zero? n) 0 (list-ref sorted idx))))

(gc-stats-reset!)
(run-my-workload)

(let* ((s    (gc-stats))
       (ring (cdr (assq 'stw-ring-ns s))))
  (display "p50 pause: ") (display (quotient (percentile ring 0.50) 1000)) (display " µs") (newline)
  (display "p95 pause: ") (display (quotient (percentile ring 0.95) 1000)) (display " µs") (newline)
  (display "p99 pause: ") (display (quotient (percentile ring 0.99) 1000)) (display " µs") (newline))
```

### When to use `(gc-stats)` vs `(curry profiling)`

Use `(gc-stats)` when you want to know whether a workload is GC-bound and what
the collector is doing.  Use `(curry profiling)` (see
[profiling.md](../reference/profiling.md)) when you want to know which
*functions* are consuming time.

A typical workflow: profile first to find the hot path, then use `(gc-stats)` to
determine whether the hot path is CPU-bound (`major-count` stays low) or
GC-bound (`major-count` rising, `stw-total-ns` a large share of the run).

### Tuning the collector for your own workload

There is no backend to choose (`--gc` accepts only `own`), but how often the
collector runs can be tuned; see "Defaults" in [gc.md](../reference/gc.md):

```bash
# Collect less often: a larger heap between collections
GC_INITIAL_HEAP_SIZE=128M ./build/curry my-workload.scm

# Collect more often and keep the heap smaller
GC_FREE_SPACE_DIVISOR=6 ./build/curry my-workload.scm
```

Key observations to make:
- When `major-count` is high and each pause short, the program allocates a lot
  of short-lived data: a larger `GC_INITIAL_HEAP_SIZE` trades memory for fewer
  collections.
- When `stw-max-ns` is high, the live set is large: every collection marks all
  of it, so the pause grows with the live data, not with the allocation rate.
- `CURRY_GC_STOP_REPORT=1` prints one line per collection (time to stop the
  threads, pause, live data).

---

## Part 2 — Starting the monitoring stack

### Option A: Docker Compose

The fastest path on any platform.

```bash
# Start all four services in the background
cd tools/bench-stack
docker compose up -d

# Wait for InfluxDB to finish its one-time initialisation
sleep 10

# Run benchmarks (from the repo root)
cd ../..
./build/curry tests/bench.scm

# Open the dashboard
open http://localhost:3000    # admin / admin
# → Dashboards → Curry Benchmarks → Curry Bench

# Stop and remove containers (data volumes are preserved)
docker compose -f tools/bench-stack/docker-compose.yml down

# Also remove the volumes (wipes all stored data)
docker compose -f tools/bench-stack/docker-compose.yml down -v
```



#### Step 2 — Pull images

```bash
container pull eclipse-mosquitto:2
container pull influxdb:2
container pull telegraf:latest
container pull grafana/grafana:latest
```

#### Step 3 — Start Mosquitto

```bash
container run -d \
  --name curry-mosquitto \
  -p 1883:1883 \
  -v "$(pwd)/tools/bench-stack/mosquitto.conf:/mosquitto/config/mosquitto.conf" \
  eclipse-mosquitto:2
```

Verify: `container logs curry-mosquitto` should show `mosquitto version 2.x starting`.

#### Step 4 — Start InfluxDB

```bash
container run -d \
  --name curry-influxdb \
  -p 8086:8086 \
  -e DOCKER_INFLUXDB_INIT_MODE=setup \
  -e DOCKER_INFLUXDB_INIT_USERNAME=admin \
  -e DOCKER_INFLUXDB_INIT_PASSWORD=currybench \
  -e DOCKER_INFLUXDB_INIT_ORG=curry \
  -e DOCKER_INFLUXDB_INIT_BUCKET=benchmarks \
  -e DOCKER_INFLUXDB_INIT_ADMIN_TOKEN=curry-bench-token \
  influxdb:2
```

Wait for it to be ready (the init script runs a one-time setup):

```bash
until container exec curry-influxdb influx ping --skip-verify 2>/dev/null; do
  sleep 2
done
echo "InfluxDB ready"
```

#### Step 5 — Start Telegraf with its own config

Telegraf needs to reach Mosquitto and InfluxDB.  Apple containers have no
service names, so use the containers' own addresses.  List them:

```bash
container ls
```

Read the address of `curry-mosquitto` and of `curry-influxdb` from the output
(for example `192.168.64.2` and `192.168.64.3`) and put them in two shell
variables.  An address can change when a container is removed and created
again, so read it again after you recreate one:

```bash
MOSQUITTO_ADDR=192.168.64.2     # replace with the address from `container ls`
INFLUXDB_ADDR=192.168.64.3      # replace with the address from `container ls`
```

Create an Apple-containers-specific Telegraf config.  The heredoc delimiter is
not quoted, so the shell puts the two addresses into the file:

```bash
mkdir -p /tmp/curry-bench

cat > /tmp/curry-bench/telegraf.conf << TOML
[agent]
  interval            = "2s"
  round_interval      = true
  flush_interval      = "5s"

[[inputs.mqtt_consumer]]
  servers   = ["tcp://${MOSQUITTO_ADDR}:1883"]
  topics    = ["curry/bench/events"]
  client_id = "telegraf-curry-bench"
  data_format = "json_v2"

  [[inputs.mqtt_consumer.json_v2]]
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "mean"             type = "float"   optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "p99"              type = "float"   optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "gc_stw_count"     type = "int"     optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "gc_stw_max_us"    type = "int"     optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "gc_p99_us"        type = "int"     optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "gc_major_count"   type = "int"     optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "gc_heap_bytes"    type = "int"     optional = true
    [[inputs.mqtt_consumer.json_v2.field]]
      path = "gc_stw_total_us"  type = "int"     optional = true
    [[inputs.mqtt_consumer.json_v2.tag]]
      path = "event"
    [[inputs.mqtt_consumer.json_v2.tag]]
      path = "benchmark"
    [[inputs.mqtt_consumer.json_v2.tag]]
      path = "gc"
    [[inputs.mqtt_consumer.json_v2.tag]]
      path = "mode"

[[outputs.influxdb_v2]]
  urls         = ["http://${INFLUXDB_ADDR}:8086"]
  token        = "curry-bench-token"
  organization = "curry"
  bucket       = "benchmarks"
TOML

container run -d \
  --name curry-telegraf \
  -v /tmp/curry-bench/telegraf.conf:/etc/telegraf/telegraf.conf:ro \
  telegraf:latest
```

#### Step 6 — Start Grafana with its own datasource

The provisioned datasource points to `http://influxdb:8086`, which only works
inside the Docker Compose network.  Create an override that uses the address
of the InfluxDB container (`INFLUXDB_ADDR` from Step 5):

```bash
mkdir -p /tmp/curry-bench/provisioning/datasources
mkdir -p /tmp/curry-bench/provisioning/dashboards

cat > /tmp/curry-bench/provisioning/datasources/influxdb.yaml << YAML
apiVersion: 1
datasources:
  - name: InfluxDB
    type: influxdb
    access: proxy
    url: http://${INFLUXDB_ADDR}:8086
    jsonData:
      version: Flux
      organization: curry
      defaultBucket: benchmarks
    secureJsonData:
      token: curry-bench-token
    isDefault: true
    editable: true
YAML

# Copy the dashboard JSON and the provider config from the repo
cp tools/bench-stack/grafana/provisioning/dashboards/curry-bench.json \
   /tmp/curry-bench/provisioning/dashboards/
cp tools/bench-stack/grafana/provisioning/dashboards/provider.yaml \
   /tmp/curry-bench/provisioning/dashboards/

container run -d \
  --name curry-grafana \
  -p 3000:3000 \
  -e GF_SECURITY_ADMIN_PASSWORD=admin \
  -e GF_USERS_ALLOW_SIGN_UP=false \
  -v /tmp/curry-bench/provisioning:/etc/grafana/provisioning:ro \
  grafana/grafana:latest
```

Open `http://localhost:3000` (admin / admin) and navigate to
**Dashboards → Curry Benchmarks → Curry Bench**.

#### Stopping and cleaning up

```bash
container stop curry-grafana curry-telegraf curry-influxdb curry-mosquitto
container rm   curry-grafana curry-telegraf curry-influxdb curry-mosquitto
rm -rf /tmp/curry-bench
```

#### Apple vs Docker comparison

| Feature | Docker Compose | Apple Containers |
|---------|---------------|-----------------|
| Setup | One `docker compose up -d` | Four separate `container run` commands |
| Inter-service DNS | Built-in (service names work) | Not available — use each container's address from `container ls` |
| Config sharing | `docker-compose.yml` mounts volumes | Separate configs in `/tmp/curry-bench/` |
| Performance | Runs via hypervisor | Native Virtualization.framework — lower overhead |
| Data persistence | Named Docker volumes | Not covered above — add `-v /path/on/host:/data` per service |
| Requires Docker Desktop | Yes | No — built into macOS 26 |

---

## Part 3 — Customizing Grafana dashboards

### Anatomy of a Flux query

Every panel in the Curry Bench dashboard uses InfluxDB's Flux query language.
A typical panel query looks like this:

```flux
from(bucket: "benchmarks")
  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)
  |> filter(fn: (r) => r["_measurement"] == "mqtt_consumer")
  |> filter(fn: (r) => r["event"] == "result")
  |> filter(fn: (r) => r["_field"] == "mean")
  |> aggregateWindow(every: v.windowPeriod, fn: last, createEmpty: false)
  |> yield(name: "mean")
```

To edit a panel: click the panel title → **Edit** → select the **Query** tab.
The query editor has an **Explain** button that describes what each pipe stage does.

### Adding a new metric to an existing panel

Suppose you want to overlay `p50` latency alongside `mean` on the existing
time-series panel.  Duplicate the query (click **+ Add query**) and change
`r["_field"] == "mean"` to `r["_field"] == "p50"`.  Give the new series a
different alias under **Options → Legend**.

### Adding a new panel

1. Open the dashboard → click **Add** (top-right) → **Add visualization**.
2. Choose **InfluxDB** as the data source.
3. Start from this minimal template and adapt:

```flux
from(bucket: "benchmarks")
  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)
  |> filter(fn: (r) => r["_measurement"] == "mqtt_consumer")
  |> filter(fn: (r) => r["event"] == "result")
  |> filter(fn: (r) => r["_field"] == "gc_nursery_used")
  |> group(columns: ["benchmark", "gc"])
  |> aggregateWindow(every: v.windowPeriod, fn: last, createEmpty: false)
```

4. Choose a visualization type (Time series, Bar chart, Gauge, Stat, Table).
5. Click **Apply** to save the panel to the dashboard.

### Filtering to a specific benchmark

Add a filter stage after the measurement filter:

```flux
  |> filter(fn: (r) => r["benchmark"] == "alloc-short")
```

Or use a Grafana variable (Dashboard settings → Variables → Add variable) to
let users select a benchmark from a dropdown:

```flux
  |> filter(fn: (r) => r["benchmark"] == "${benchmark_var}")
```

### Comparing two curry builds on one panel

Every result carries a `gc` tag, the value of `(gc-mode)`: always `own` since
2.0 (results from 1.x builds say `boehm`). To compare two builds, group by the
`mode` tag, or by `gc` when the history holds runs from both 1.x and 2.0:

```flux
from(bucket: "benchmarks")
  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)
  |> filter(fn: (r) => r["_measurement"] == "mqtt_consumer")
  |> filter(fn: (r) => r["event"] == "result")
  |> filter(fn: (r) => r["_field"] == "mean")
  |> group(columns: ["benchmark", "gc"])
  |> aggregateWindow(every: v.windowPeriod, fn: last, createEmpty: false)
```

The legend then shows `alloc-short / boehm` and `alloc-short / own` as
separate lines.

### Computing a ratio column in a table panel

Use Flux's `join` transformation to put both on the same row:

```flux
old = from(bucket: "benchmarks")
  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)
  |> filter(fn: (r) => r["_measurement"] == "mqtt_consumer"
            and r["event"] == "result"
            and r["_field"] == "mean"
            and r["gc"] == "boehm")
  |> last()

new = from(bucket: "benchmarks")
  |> range(start: v.timeRangeStart, stop: v.timeRangeStop)
  |> filter(fn: (r) => r["_measurement"] == "mqtt_consumer"
            and r["event"] == "result"
            and r["_field"] == "mean"
            and r["gc"] == "own")
  |> last()

join(tables: {old: old, new: new}, on: ["benchmark"])
  |> map(fn: (r) => ({r with ratio: r._value_new / r._value_old}))
```

The **Transformation** tab in the panel editor (not the query tab) also lets
you add calculated fields without writing Flux — useful for simple ratios.

### Persisting dashboard changes

Grafana stores dashboard edits only in its internal database by default.  To
commit your changes back to the repo:

1. Open the dashboard → **Dashboard settings** (gear icon) → **JSON Model**.
2. Copy the entire JSON.
3. Replace `tools/bench-stack/grafana/provisioning/dashboards/curry-bench.json`
   with the copied JSON.
4. Commit.

On the next `docker compose up -d` (or Apple containers run), Grafana reloads
the dashboard from the provisioned file automatically.

> **Note**: When a dashboard is provisioned from a file, the **Save** button in
> the Grafana UI is disabled — changes made in the browser are ephemeral.  This
> is intentional: it prevents an interactive edit from diverging silently from
> the committed version.  To make the **Save** button available for interactive
> editing, change `editable: false` to `editable: true` in
> `tools/bench-stack/grafana/provisioning/datasources/influxdb.yaml`, or
> temporarily set `GF_DASHBOARDS_ALLOW_UI_UPDATES_FROM_VIEWERS=true` in the
> Grafana environment.

---

## Part 4 — Publishing your own metrics to Grafana

Any Curry program can publish arbitrary metrics to the same pipeline.  The
Telegraf config accepts any JSON object on the `curry/bench/events` topic —
fields not listed in `telegraf.conf` are silently ignored, so you can add new
fields without restarting Telegraf, but you must add them to `telegraf.conf`
to make them visible in Grafana.

### Minimal example: publish a custom timing

```scheme
(import (curry mqtt))
(import (curry json))

(define client (mqtt-connect "localhost" 1883 "my-program"))

(define (publish-result name ms)
  (mqtt-publish client "curry/bench/events"
    (json-stringify
      `((event      . "result")
        (benchmark  . ,name)
        (gc         . ,(symbol->string (gc-mode)))
        (mode       . "custom")
        (mean       . ,ms)
        (iterations . 1)
        (timestamp_ms . ,(inexact->exact (floor (* 1000 (current-second)))))))
    1))   ; QoS 1 — wait for broker ack

(define t0 (current-jiffy))
(run-my-thing)
(define ms (* 1000.0 (/ (- (current-jiffy) t0) (jiffies-per-second))))

(publish-result "my-thing" ms)
(mqtt-disconnect client)
```

This appears on the **Mean time per benchmark** and **Latest results table**
panels immediately, tagged as `benchmark=my-thing mode=custom`.

### Adding a custom field

1. Add the field to your JSON payload:

```scheme
`((event          . "result")
  (benchmark      . "my-thing")
  ...
  (my_custom_ns   . ,elapsed-nanoseconds))
```

2. Add a field entry to `tools/bench-stack/telegraf.conf`:

```toml
[[inputs.mqtt_consumer.json_v2.field]]
  path     = "my_custom_ns"
  type     = "int"
  optional = true
```

3. Restart Telegraf (`docker compose restart telegraf` or
   `container restart curry-telegraf`).

4. In Grafana, create a new panel with
   `r["_field"] == "my_custom_ns"` in the Flux query.

---

## Part 5 — Checking which fields are available

If you are unsure which fields or tags Telegraf has ingested, query InfluxDB
directly:

```bash
# List all tags and their values in the benchmarks bucket
curl -s \
  -H "Authorization: Token curry-bench-token" \
  -H "Content-Type: application/json" \
  --data-urlencode 'q=SHOW TAG KEYS ON benchmarks' \
  "http://localhost:8086/query"
```

Or from the InfluxDB Data Explorer UI (`http://localhost:8086`, admin /
currybench → **Data Explorer**): select the `benchmarks` bucket and use the
schema browser on the left to see every measurement, tag, and field currently
stored.

---

## See also

- [`docs/reference/benchmarking.md`](../reference/benchmarking.md) — full field reference for `(gc-stats)`, MQTT schema, bench suite details
- [`docs/reference/profiling.md`](../reference/profiling.md) — `(curry profiling)` API, `**eval-profiler**`, `,profile` REPL command
- [`docs/reference/gc.md`](../reference/gc.md) — GC architecture, `gen_alloc_pinned`, pinned slot scanning, when to use each backend
- [`tools/bench-stack/README.md`](../../tools/bench-stack/README.md) — quick-reference card for the monitoring stack
