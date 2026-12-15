# Profiling Qt programs with the sampler and Grafana

`tools/profile-apps/` runs one of the Qt examples under the sampling profiler
(`(curry profiling)`) and sends the result to the bench stack, so the
**Curry Profile** dashboard in Grafana shows where a program spends its time.
Start the stack first: see [guide-monitoring.md](guide-monitoring.md), Part 2.

```bash
# a Release build with the Qt6 module (a Debug build gives misleading numbers)
cmake -B build-rel -DCMAKE_BUILD_TYPE=Release -DBUILD_MODULE_QT6=ON -DBUILD_LLVM=ON \
      -DCMAKE_PREFIX_PATH="$(brew --prefix llvm)"
cmake --build build-rel -j$(sysctl -n hw.logicalcpu)

# BINARY APP SECONDS [LABEL] [example options]
tools/profile-apps/run.sh build-rel/curry maze4d 30
tools/profile-apps/run.sh build-rel/curry spacetime 30 spacetime-spin0.9 --spin 0.9
```

`MQTT_HOST` is the broker's address (default `localhost`). With Apple's
`container` tool, use the container's own address (`container ls`).
A binary built outside the source tree needs
`CURRY_MODULE_PATH=<repo>/lib/curry/modules`; `run.sh` sets it.

A window opens for the length of the run. The maze is steered (forward, turns,
a step through w every five seconds); spacetime plays by itself.
`profile-app.scm --file PATH` loads another copy of the example, which is how
two versions are compared: run them alternately, three rounds each.

## What is sent

Once a second, to `curry/profile/events`: the sampler's self and inclusive
samples per procedure, the number of samples, the timer ticks, and (from
`run.sh`) the process's CPU and resident memory. Telegraf stores them in the
measurement `curry_profile`; `tools/profile-apps/make-dashboard.py` writes the
dashboard JSON.

## Reading the result

The sampler sees Scheme frames only. A Qt program waits in `run-event-loop`,
and Qt and the GPU driver run there too, so all of that is charged to
`<toplevel>` whether the process was busy or idle. Read three things together:

- **Samples outside `<toplevel>`**: small (the examples give 1 to 3%) means
  Scheme code is not what to speed up.
- **CPU of the process** and **timer ticks per second**: the first tells busy
  from idle, the second tells whether the 16 ms timer keeps up.
- **A native sample** (`sample PID 8 -file out.txt` on macOS) of the main
  thread, to see which Qt calls the time goes to.

The driver's own globals start with `pa:`. Everything is loaded into one
global environment, so a plain name such as `ticks` would collide with the
example's own.
