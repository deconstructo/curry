# Module: `(curry rpi)`

*v1.0.0 — 2026-05-28*

Raspberry Pi and Linux embedded hardware — GPIO, I2C, SPI, PWM, V4L2 camera,
UART, 1-Wire, hardware watchdog, and board detection.

**Platform:** Linux only. Compiled when `-DBUILD_MODULE_RPI=ON` and target is Linux.

## Import

```scheme
(import (curry rpi))
```

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_MODULE_RPI=ON
cmake --build build -j$(nproc)

# Dependency
sudo apt install libgpiod-dev
```

`(curry rpi)` is a Scheme library (`lib/curry/modules/curry/rpi.scm`) over the C module
`(curry rpi-core)`. Import `(curry rpi)`; `rpi-core` is internal and can change. When you
install over an older version, delete the old `lib/curry/modules/curry/rpi.so`, which
would be loaded in place of the library. The error `module not found: curry/rpi-core`
means that curry was built without `-DBUILD_MODULE_RPI=ON`.

---

## GPIO — `libgpiod`

Uses the modern Linux GPIO character device (`/dev/gpiochipN`).

```scheme
; Open a GPIO line.  dir: 'input | 'output, or for edge events
; 'rising | 'falling | 'both
(gpio-open 'pin11 dir)             ; → handle, by connector pin (see Boards)
(gpio-open chip-num pin-num dir)   ; → handle, by numbers

(gpio-read  handle)                ; → 0 or 1
(gpio-write handle value)
(gpio-close handle)
(gpio?      v)

; Synchronous edge wait, on a line opened with 'rising, 'falling or 'both.
; Returns 'rising, 'falling, or #f on timeout.
(gpio-wait-edge handle)
(gpio-wait-edge handle timeout-ms)

; Asynchronous edge watcher (background thread), on such a line.
; proc is called as (proc edge timestamp): 'rising or 'falling, and the
; kernel's monotonic clock in nanoseconds (not the date).
(gpio-watch   handle proc)
(gpio-unwatch watcher)
(watcher?     v)
```

### Example — blink and interrupt

```scheme
(import (curry rpi))
(import (srfi 18))

; Blink LED on BCM4 five times
(define led (gpio-open 0 4 'output))
(let loop ((i 0))
  (when (< i 5)
    (gpio-write led 1) (thread-sleep! 0.5)
    (gpio-write led 0) (thread-sleep! 0.5)
    (loop (+ i 1))))
(gpio-close led)

; Watch button on BCM17 for 30 s
(define btn (gpio-open 0 17 'both))
(define w   (gpio-watch btn
               (lambda (edge timestamp)
                 (display (symbol->string edge)) (newline))))
(thread-sleep! 30)
(gpio-unwatch w)
(gpio-close btn)
```

One line has one watcher or one waiting `gpio-wait-edge` at a time. While it has,
`gpio-close`, `gpio-wait-edge` and `gpio-watch` on that line raise an error; for a
watcher, call `gpio-unwatch` first, but not from a `gpio-watch` callback. An error
raised in the callback is printed to the standard error output and the watcher goes on.
The callback runs on its own thread and does not see `parameterize` bindings.

libgpiod 1.x and 2.x both work. The version is chosen when curry is compiled, so
rebuild curry after an upgrade from one to the other.

---

## I2C

Direct `ioctl` on `/dev/i2c-N`.

```scheme
(i2c-open  'pin3)                      ; → handle, by either pin of the bus (see Boards)
(i2c-open  bus-num)                    ; → handle  (/dev/i2c-N)
(i2c-read  handle addr reg nbytes)     ; → bytevector
(i2c-write handle addr reg bvec)
(i2c-close handle)
(i2c?      v)
```

### Example — MPU-6050 accelerometer

```scheme
(import (curry rpi))

(define imu (i2c-open 1))
(i2c-write imu #x68 #x6B (bytevector 0))   ; wake up MPU-6050

(define raw (i2c-read imu #x68 #x3B 6))    ; ACCEL_XOUT_H
(define ax  (/ (+ (* (bytevector-u8-ref raw 0) 256)
                   (bytevector-u8-ref raw 1))
               16384.0))                    ; ±2g range
(display (string-append "Ax = " (number->string ax) " g")) (newline)
(i2c-close imu)
```

---

## SPI

Direct `ioctl` on `/dev/spidevN.M`.

```scheme
(spi-open     'pin24 speed-hz mode)      ; → handle, by chip-select pin (see Boards)
(spi-open     bus device speed-hz mode)  ; → handle  (mode 0–3)
(spi-transfer handle tx-bvec)            ; → rx-bytevector (full-duplex)
(spi-close    handle)
(spi?         v)
```

### Example — MCP3008 ADC

```scheme
(import (curry rpi))

(define adc (spi-open 0 0 1350000 0))

(define (mcp3008-read ch)
  (let* ((cmd (bytevector #x01 (+ #x80 (* ch 16)) #x00))
         (rx  (spi-transfer adc cmd)))
    (+ (* (bitwise-and (bytevector-u8-ref rx 1) #x03) 256)
       (bytevector-u8-ref rx 2))))

(display (string-append "CH0 = " (number->string (mcp3008-read 0)))) (newline)
(spi-close adc)
```

---

## PWM — sysfs `/sys/class/pwm`

```scheme
(pwm-open    'pin32)                   ; → handle, by connector pin (see Boards)
(pwm-open    chip channel)             ; → handle
(pwm-set!    handle period-ns duty-ns)
(pwm-enable! handle)
(pwm-disable! handle)
(pwm-close   handle)
(pwm?        v)
```

### Enable hardware PWM on Pi

```bash
# /boot/config.txt:   dtoverlay=pwm,pin=18,func=2
```

### Example — servo neutral position

```scheme
(import (curry rpi))
(import (srfi 18))

(define servo (pwm-open 0 0))
(pwm-set! servo 20000000 1500000)   ; 20 ms period, 1.5 ms = neutral
(pwm-enable! servo)
(thread-sleep! 2)
(pwm-disable! servo)
(pwm-close servo)
```

---

## Camera — V4L2

Supports any V4L2-compatible capture device (Pi Camera Module 1/2,
USB webcams, CSI cameras via `bcm2835-v4l2`).

```scheme
; Open device and start streaming immediately.
; format: 'yuyv (default) | 'mjpeg | 'rgb24 | 'grey | 'h264
(camera-open path width height)
(camera-open path width height format)   ; → handle

; Capture one frame (blocks up to 1 s).
; Returns raw pixel data:
;   'yuyv  → 2 bytes/pixel (Y₀ U Y₁ V per 2 pixels)
;   'mjpeg → JPEG payload  (pass to (curry image) to decode)
;   'rgb24 → 3 bytes/pixel (R G B)
;   'grey  → 1 byte/pixel  (luminance Y)
(camera-capture handle)     ; → bytevector

(camera-width  handle)      ; → fixnum
(camera-height handle)      ; → fixnum
(camera-format handle)      ; → symbol
(camera-close  handle)
(camera?       v)
```

### Enable Pi Camera V4L2

```bash
# Pi Camera Module 1/2 (legacy stack):
sudo modprobe bcm2835-v4l2

# /boot/config.txt permanent:
# start_x=1
# gpu_mem=128
# Add to /etc/modules: bcm2835-v4l2

# Verify:
v4l2-ctl --list-devices
```

### Example — capture JPEG and save PNG

```scheme
(import (curry rpi))
(import (curry image))

(define cam   (camera-open "/dev/video0" 1280 720 'mjpeg))
(define frame (camera-capture cam))
(camera-close cam)

(image-save (image-from-jpeg-bytes frame) "/tmp/snapshot.png")
(display "Saved /tmp/snapshot.png") (newline)
```

### YUYV frame processing

YUYV packs 4 bytes per 2 pixels: `[Y₀ U Y₁ V]`. To extract luminance:

```scheme
(define (yuyv-luminance bvec)
  ;; Mean Y value: every other byte starting at 0
  (let* ((n   (bytevector-length bvec))
         (sum (let lp ((i 0) (s 0))
                (if (>= i n) s
                    (lp (+ i 2) (+ s (bytevector-u8-ref bvec i)))))))
    (/ (exact->inexact sum) (/ n 2.0))))
```

---

## UART / serial port — `termios`

```scheme
; Open at baud rate with 8N1 raw mode.
; Supported baud: 1200 2400 4800 9600 19200 38400 57600 115200 230400 460800 921600
(uart-open path baud)             ; → handle

(uart-read      handle n)         ; → bytevector  (blocks until n bytes)
(uart-write     handle bvec)
(uart-read-line handle)           ; → string | #f  (reads until '\n', 1 s timeout)
(uart-read-line handle timeout-ms)
(uart-available? handle)          ; → fixnum  (bytes in buffer, non-blocking)
(uart-close     handle)
(uart?          v)
```

### Enable GPIO UART

```bash
# /boot/config.txt:
# enable_uart=1
# dtoverlay=disable-bt      # free UART0 from Bluetooth
#
# Device:  /dev/ttyAMA0  (Pi 3/4/5 primary UART)
#          /dev/ttyS0    (mini-UART, lower quality)
```

### Example — GPS NMEA sentences

```scheme
(import (curry rpi))

(define gps (uart-open "/dev/ttyAMA0" 9600))
(let loop ((i 0))
  (when (< i 10)
    (let ((line (uart-read-line gps 2000)))
      (when line (display line) (newline))
      (loop (+ i 1)))))
(uart-close gps)
```

---

## 1-Wire — DS18B20 temperature sensor

Uses the Linux `w1-therm` kernel driver via sysfs.

```scheme
(w1-devices)         ; → list of path strings  (/sys/bus/w1/devices/28-xxxx)
(w1-temperature path); → flonum (°C)
(w1-raw path)        ; → string (raw w1_slave content)
```

### Enable 1-Wire

```bash
# /boot/config.txt:   dtoverlay=w1-gpio
# Connect DS18B20 DATA to GPIO4 (pin 7) with 4.7 kΩ pull-up to 3.3 V
```

### Example

```scheme
(import (curry rpi))

(for-each (lambda (d)
            (display (string-append d ": "
                                    (number->string (w1-temperature d))
                                    " °C"))
            (newline))
          (w1-devices))
```

---

## Hardware watchdog

```scheme
; Open /dev/watchdog; optional timeout in seconds.
; Starts counting immediately — kick soon!
(watchdog-open)
(watchdog-open timeout-secs)   ; → handle

; Reset the timer (call more often than the timeout to prevent reboot).
(watchdog-kick handle)

; Read the current hardware timeout in seconds.
(watchdog-timeout handle)      ; → fixnum

; Disarm (write magic 'V') and close.  System will NOT reboot.
; Omit this call (or let the process crash) for a guaranteed reboot.
(watchdog-close handle)
(watchdog? v)
```

### Example — supervised service

```scheme
(import (curry rpi))
(import (srfi 18))

(define wdt (watchdog-open 30))
(display (string-append "WDT timeout: "
                        (number->string (watchdog-timeout wdt)) " s")) (newline)

; Background heartbeat — kick every 15 s. spawn/send!/receive/self are
; core builtins (curry's actor system), no import needed.
(spawn (lambda ()
         (let loop ()
           (thread-sleep! 15)
           (watchdog-kick wdt)
           (loop))))

; Main work here ...

(watchdog-close wdt)
```

---

## Board detection

```scheme
(rpi-model)       ; → string  "Raspberry Pi 4 Model B Rev 1.4" | #f
(rpi-serial)      ; → string  (16-hex-digit serial number) | #f
(rpi-memory-mb)   ; → fixnum  (total RAM in MiB)
(rpi-os-info)     ; → alist   ((kernel . "6.1.21-v8+") (distro . "Raspbian..."))
```

### Example

```scheme
(import (curry rpi))

(display (rpi-model))      (newline)   ; "Raspberry Pi 4 Model B Rev 1.4"
(display (rpi-memory-mb))  (newline)   ; 4096
(display (rpi-serial))     (newline)   ; "10000000abcdef01"
(for-each (lambda (kv) (display (car kv)) (display ": ")
                       (display (cdr kv)) (newline))
          (rpi-os-info))
; kernel: 6.1.21-v8+
; distro: Raspbian GNU/Linux 12 (bookworm)
```

---

## Boards

curry knows the 40-pin connector of these boards:

| Board | Id | State |
|---|---|---|
| Orange Pi 5 Plus | `rockchip,rk3588-orangepi-5-plus` | tested |
| Raspberry Pi 4 Model B | `raspberrypi,4-model-b` | not tested yet |
| Raspberry Pi 3 Model B | `raspberrypi,3-model-b` | not tested yet |
| Raspberry Pi 3 Model B+ | `raspberrypi,3-model-b-plus` | not tested yet |

```scheme
(rpi-board-info)        ; → alist, or #f on another board
; ((name . "Orange Pi 5 Plus") (id . "rockchip,rk3588-orangepi-5-plus") (status . tested))

(rpi-pin-info 'pin22)   ; → alist; 'pin1 to 'pin40
; ((pin . pin22)
;  (signal . "GPIO1_A2")
;  (gpio 1 2)
;  (functions (i2c 4 sda "add i2c4-m3 to the overlays= line of ...")
;             (pwm 0 0 enabled)
;             (spi 4 sclk "add spi4-m2-cs0-spidev to the overlays= line of ...")))
```

- `signal` is the board maker's name of the line, or `"3.3V"`, `"5V"` or `"GND"`.
- `gpio` is the chip and line for `gpio-open`, or `#f` for a power pin.
- `functions` lists what the pin can do besides GPIO: `(i2c BUS sda|scl HOW)`,
  `(spi BUS sclk|miso|mosi|(cs N) HOW)` and `(pwm CHIP CHANNEL HOW)`. HOW is the symbol
  `enabled` if the function is connected to this pin now, or else a string that says how
  to enable it. CHIP is `#f` if the PWM output is not enabled on this pin.

Each string is for one function alone. A pin can have only one function at a time, and a
controller can be connected to only one set of pins. For two at once on one controller,
use the combined overlay in place of the two single ones: `spi0-m2-cs0-cs1-spidev` or
`spi4-m1-cs0-cs1-spidev` on the Orange Pi, `pwm-2chan` on a Raspberry Pi. The analogue
audio output of a Raspberry Pi 3 uses both PWM channels too.

The chip numbers are read from the running system, because the kernel can number the
chips differently after an update or a restart. On a board without a board file,
`rpi-pin-info` raises an error. All other procedures work there as before.

### Opening a pin by name

A pin name is the position on the 40-pin connector, so the same program runs on every
board in the table:

```scheme
(import (curry rpi))
(define led   (gpio-open 'pin11 'output))
(define bus   (i2c-open 'pin3))               ; SDA or SCL
(define adc   (spi-open 'pin24 1000000 0))    ; the chip-select pin
(define servo (pwm-open 'pin32))
```

These raise an error, with what to do about it:

- a power pin, or a pin without the function on this board,
- a function that is not enabled on that pin,
- `gpio-open` on a pin that I2C, SPI or PWM is connected to now, because that would
  disconnect it. Only functions in the chip's file are noticed: not a serial console,
  for example, nor I2C on pins 27 and 28 of a Raspberry Pi.

Not every pin has the same functions on every board: `rpi-pin-info` shows them. The
calls with numbers do none of these checks. They also work on a board without a board
file, but the numbers differ from board to board.

### Adding a board

Add one Scheme file, with no change to the C code:

1. Find the board's id: `tr '\0' '\n' < /proc/device-tree/compatible`. Use the first
   line, which names the board. The other lines name the chip.
2. Copy the file of a similar board in `lib/curry/modules/curry/rpi-boards/` to
   `<id>.scm`, and put the id in its `define-library` line.
3. Write the 40 signals in the order of the connector, pin 1 first. Take them from the
   maker's documents and name the source in a comment. Use `'untested` until the file
   was tried on the board.
4. For a chip that is not in `rpi-soc/` yet, add a file there. The comments in
   `rpi-board.scm` describe both formats.

To try a file without installing it, put it in `curry/rpi-boards/` under a directory
named in `CURRY_MODULE_PATH`. The test `rpi_board` checks every file in the source tree
and needs no hardware.

---

## Hardware testing guide

### Prerequisites

| Interface | Kernel module / config | Package |
|---|---|---|
| GPIO | Built-in | `libgpiod-dev` (build time) |
| I2C | `sudo raspi-config` → I2C | none |
| SPI | `sudo raspi-config` → SPI | none |
| Camera | `bcm2835-v4l2` or `rpicam` | none |
| UART | `/boot/config.txt`: `enable_uart=1` | none |
| 1-Wire | `/boot/config.txt`: `dtoverlay=w1-gpio` | none |
| PWM | `/boot/config.txt`: `dtoverlay=pwm,pin=18,func=2` | none |
| Watchdog | Always available | none |

### Smoke tests (run on Pi)

```bash
# GPIO: blink LED on BCM4
./build/curry -e '(import (curry rpi)) (import (srfi 18))
  (define led (gpio-open 0 4 '"'"'output))
  (gpio-write led 1) (thread-sleep! 0.5) (gpio-write led 0)
  (gpio-close led) (display "GPIO OK\n")'

# I2C: open bus 1
./build/curry -e '(import (curry rpi))
  (define b (i2c-open 1)) (i2c-close b) (display "I2C OK\n")'

# SPI: loopback (connect MOSI pin 19 → MISO pin 21)
./build/curry -e '(import (curry rpi))
  (define s (spi-open 0 0 1000000 0))
  (define tx (bytevector #xAB #xCD))
  (display (equal? (bytevector->list (spi-transfer s tx))
                   (list #xAB #xCD)))
  (spi-close s) (newline)'

# Camera
./build/curry -e '(import (curry rpi))
  (define c (camera-open "/dev/video0" 640 480 '"'"'yuyv))
  (define f (camera-capture c))
  (display (bytevector-length f)) (newline)
  (camera-close c)'

# 1-Wire DS18B20
./build/curry -e '(import (curry rpi))
  (for-each (lambda (d) (display (w1-temperature d)) (newline))
            (w1-devices))'

# Board info
./build/curry -e '(import (curry rpi))
  (display (rpi-model)) (newline)
  (display (rpi-memory-mb)) (display " MiB\n")'
```

### Simulation-mode tests (any platform)

```bash
./build/curry tests/rpi_tests.scm
```

These tests verify the Scheme API surface, mathematical helpers (YUYV
processing, NMEA parsing), and the controller synthesis pipeline without
requiring any hardware.

---

## Procedure index

| Procedure | Description |
|---|---|
| `gpio-open pin dir`, `gpio-open chip line dir` | Open GPIO line |
| `gpio-read h` | Read logic level (0/1) |
| `gpio-write h v` | Write logic level |
| `gpio-close h` | Release line |
| `gpio-wait-edge h [ms]` | Synchronous edge wait |
| `gpio-watch h proc` | Async edge callback |
| `gpio-unwatch w` | Stop watcher |
| `i2c-open pin-or-bus` | Open I2C bus |
| `i2c-read h addr reg n` | Read n bytes from register |
| `i2c-write h addr reg bv` | Write to register |
| `spi-open pin hz mode`, `spi-open bus dev hz mode` | Open SPI device |
| `spi-transfer h tx` | Full-duplex transfer |
| `pwm-open pin`, `pwm-open chip ch` | Open PWM channel |
| `pwm-set! h period-ns duty-ns` | Set timing |
| `pwm-enable! h` | Start output |
| `pwm-disable! h` | Stop output |
| `camera-open path w h [fmt]` | Open V4L2 device |
| `camera-capture h` | Capture one frame |
| `camera-width/height/format h` | Accessors |
| `uart-open path baud` | Open serial port |
| `uart-read h n` | Read n bytes |
| `uart-write h bv` | Write bytes |
| `uart-read-line h [ms]` | Read line (string) |
| `uart-available? h` | Bytes waiting |
| `w1-devices` | List sensor paths |
| `w1-temperature path` | °C temperature |
| `w1-raw path` | Raw sysfs string |
| `watchdog-open [secs]` | Open watchdog |
| `watchdog-kick h` | Pet the dog |
| `watchdog-timeout h` | Current timeout |
| `watchdog-close h` | Disarm and close |
| `rpi-model` | Board model string |
| `rpi-serial` | Board serial string |
| `rpi-memory-mb` | RAM in MiB |
| `rpi-os-info` | Kernel/distro alist |
| `rpi-board-info` | Name, id and state of the board, or `#f` |
| `rpi-pin-info pin` | Signal, GPIO line and functions of a connector pin |
