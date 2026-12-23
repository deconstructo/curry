# Curry Scheme on the Orange Pi 5 Plus

How to use GPIO, I2C, SPI and PWM from `(curry rpi)` on an Orange Pi 5 Plus (RK3588)
without `sudo`. The procedures are the same as on a Raspberry Pi; see
[the module reference](../reference/module-rpi.md) and the
[Raspberry Pi guide](RPI.md) for examples. What differs is the numbering, and how
the interfaces are enabled.

Checked on Orange Pi's Ubuntu 22.04 image, kernel `6.1.43-rockchip-rk3588`, with
libgpiod 1.6.3. Another image may use other file names or numbers.

## 1. Build

```bash
sudo apt install build-essential cmake pkg-config libgc-dev libgmp-dev libmpfr-dev libreadline-dev libssl-dev libgpiod-dev i2c-tools
cmake -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_MODULE_RPI=ON
cmake --build build -j$(nproc)
```

## 2. Choose the pins

This guide enables SPI0 (group M2) and PWM0 (group M2):

| Function | Chip pin |
|---|---|
| SPI0 MISO | GPIO1_B1 |
| SPI0 MOSI | GPIO1_B2 |
| SPI0 CLK | GPIO1_B3 |
| SPI0 CS0 | GPIO1_B4 |
| PWM0 | GPIO1_A2 |

Find their positions on the 40-pin connector in the Orange Pi 5 Plus user manual, and
disconnect anything attached to them before the first test.

The board uses two other PWM outputs itself: `fd8b0020` for the screen backlight and
`fd8b0030` for the fan. Do not use those.

## 3. Enable SPI and PWM

SPI and PWM are enabled by device tree overlays, named on the `overlays=` line of
`/boot/orangepiEnv.txt`. Keep a copy of the file, then add two names to the line:

```bash
sudo cp /boot/orangepiEnv.txt /boot/orangepiEnv.txt.bak
sudo sed -i '/^overlays=/ s/$/ spi0-m2-cs0-spidev pwm0-m2/' /boot/orangepiEnv.txt
grep '^overlays=' /boot/orangepiEnv.txt
```

If the file has no `overlays=` line, `grep` prints nothing. Add this line yourself:

```
overlays=spi0-m2-cs0-spidev pwm0-m2
```

The other overlays are in `/boot/dtb/rockchip/overlay/`. Leave out the `rk3588-` at
the start of the name and the `.dtbo` at the end. Then restart:

```bash
sudo reboot
```

Afterwards, check the result:

```bash
ls -l /dev/spidev0.0
for c in /sys/class/pwm/pwmchip*; do echo "$c -> $(readlink -f $c/device)"; done
```

The new PWM output is the chip that points to `fd8b0000.pwm`. **The chip numbers can
change** when overlays change: on the board used here the fan was `pwmchip1` before
PWM0 was enabled and `pwmchip2` after. Look at the address, not the number.

## 4. Permissions

Access goes through the groups `gpio` and `i2c`. The package `i2c-tools` sets up the
second one. Create `gpio` if it does not exist, join both, then log out and in:

```bash
sudo groupadd -f -r gpio
sudo usermod -aG gpio,i2c $USER
```

GPIO, SPI and PWM are writable only by root until udev rules change that. These rules
give them to the group `gpio`:

```bash
sudo tee /etc/udev/rules.d/99-curry-spi-pwm.rules > /dev/null <<'EOF'
SUBSYSTEM=="gpio", KERNEL=="gpiochip*", GROUP="gpio", MODE="0660"

# SPI0, chip select 0
SUBSYSTEM=="spidev", KERNEL=="spidev0.0", GROUP="gpio", MODE="0660"

# PWM0 only, matched by hardware address: the backlight (fd8b0020) and the fan
# (fd8b0030) stay writable by root only. The kernel sends "change" when a channel is
# exported; its files exist from then on.
SUBSYSTEM=="pwm", KERNEL=="pwmchip*", KERNELS=="fd8b0000.pwm", ACTION=="add|change", RUN+="/bin/sh -c 'cd /sys%p && chgrp gpio export unexport && chmod g+w export unexport; if [ -d pwm0 ]; then cd pwm0 && chgrp gpio period duty_cycle polarity enable && chmod g+w period duty_cycle polarity enable; fi'"
EOF
sudo udevadm control --reload
sudo udevadm trigger --settle --action=add --subsystem-match=gpio --subsystem-match=spidev --subsystem-match=pwm
ls -l /dev/gpiochip* /dev/spidev0.0 /sys/class/pwm/pwmchip*/export
```

The `gpiochip` devices, `/dev/spidev0.0` and one of the `export` files should now show the group `gpio`. The
rules also apply after each restart.

## 5. Numbering

| Interface | On this board | Example |
|---|---|---|
| GPIO | Bank N is `/dev/gpiochipN`. Line = 8 × group + number, with A = 0, B = 1, C = 2, D = 3 | GPIO1_A3 is `(gpio-open 1 3 'input)` |
| I2C | `/dev/i2c-N` | `(i2c-open 1)` |
| SPI | `/dev/spidev0.0` | `(spi-open 0 0 1000000 0)` |
| PWM | The chip that points to `fd8b0000.pwm`, channel 0 | `(pwm-open 0 0)` |

A pin that an overlay gives to SPI or PWM should not be used as GPIO at the same time.
The board also uses some GPIO lines itself: GPIO1_D3, for example, detects the
headphone plug. Opening such a line fails with `Device or resource busy`.
`gpioinfo gpiochip1` (package `gpiod`) lists the lines of a chip and what uses them.

## 6. Test

`tests/test_rpi.scm` opens GPIO line 0 of chip 0 as an input, I2C bus 1,
`/dev/spidev0.0` and `pwmchip0`. **It sends four bytes over SPI and a 50 Hz signal on
`pwmchip0`**, so first check in step 3 that `pwmchip0` is `fd8b0000.pwm`.

```bash
CURRY_MODULE_PATH=$PWD/build/mods ./build/curry --clear-cache tests/test_rpi.scm
```

The result should be `FAIL: 0` and `SKIP: 0`. `ctest` runs the same file as `rpi_hw`,
so once the permissions are set, every full `ctest` run sends these signals.

## 7. Undo

```bash
sudo rm /etc/udev/rules.d/99-curry-spi-pwm.rules
sudo cp /boot/orangepiEnv.txt.bak /boot/orangepiEnv.txt
sudo reboot
```

If the board does not start after a change to `/boot/orangepiEnv.txt`, put its boot
disk in another computer and restore the copy there.

## Troubleshooting

| Message | Likely cause |
|---|---|
| `spi-open: cannot open /dev/spidev0.0: No such file or directory` | The SPI overlay is not enabled (step 3) |
| `spi-open: ... Permission denied` | The udev rule is missing (step 4) |
| `pwm-open: cannot export channel ... Permission denied` | The udev rule is missing (step 4), or this is not the chip `fd8b0000.pwm` |
| `pwm-open: cannot write the files in ... Permission denied` | The rule covers `export` but not the channel's files |
| `pwm-open: ... in use by a kernel driver` | This chip is the fan or the backlight; look at the addresses (step 3) |
