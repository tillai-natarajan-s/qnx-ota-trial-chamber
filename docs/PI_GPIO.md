# Pi 5 GPIO back-end for step_rm (untested until the Pi arrives)

Pins (BCM numbering, 40-pin header): STEP=GPIO17 (pin 11), DIR=GPIO27 (pin 13), EN=GPIO22 (pin 15), GND pin 14.
A4988: STEP/DIR/ENABLE to those pins, ENABLE is active low. Pi pins are 3.3 V, A4988 logic accepts that.
Motor supply on VMOT with 100 uF across VMOT/GND. Never unplug the motor while powered.

Build (aarch64):   make TARGET=aarch64le SIM=0
Copy bin/aarch64le/* to the Pi (scp), run as root.

## Bring-up order (5 min each)
1. `gpio-rp1 get 17` works at all (BSP utility present in the image). If not found, the image lacks it: tell me.
2. `./step_rm -T`  toggles STEP 10x at 2 Hz and prints the RIO input register. Watch:
   - pin 11 with a LED+resistor or multimeter, and `gpio-rp1 get 17` in a second shell.
   - If the pin never moves but there are no errors: wrong RP1 base. Retry `-B 0x1f00000000` variants
     (the BSP i2c example uses 0x1f00074000 for I2C1, so base should be 0x1f00000000).
3. `./step_rm -b util -T`  same test through the slow utility only (proves pin numbers and wiring).
4. Motor: `./step_rm &` then `./drivectl` chain as in run_day1.sh. `cat /dev/step0` shows rate and jitter.

## What this does NOT prove
Jitter figures only count on the Pi (ClockPeriod works there; the VM refuses it). Report the real p99 from the Pi.
