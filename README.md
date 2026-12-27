# DOOM on an ESP32!

a tiny doom-style raycasting shooter running on an esp32 with a 128x64 oled. play it with a ky-023 joystick and 2 push buttons wired straight to the esp32 (no pc needed), or with a ps5 (or ps4 / xbox) controller connected to your pc (the pc reads the controller and streams it to the esp32 over usb serial).

![screenshots](screenshots.png)

*screenshots from a simulator, 128x64 pixels*

original engine, not the real doom (no wad, no colour screen).

## files

| file | what |
|------|------|
| `doom_esp32.ino` | the game, upload to the esp32 (must sit in a folder called `doom_esp32`) |
| `pad_bridge.py` | pc side: controller -> usb serial |
| `requirements.txt` | python deps for the bridge |
| `screenshots.png` | the pictures above |

## hardware

- esp32 wroom-32 dev board (esp32 devkit v1 / devkitc)
- 1.3" 128x64 i2c oled, sh1106 (0x3C or 0x3D, auto-detected)
- ky-023 joystick and 2 tactile push buttons
- 400-hole breadboard + jumper wires
- usb **data** cable to the pc

the devkit covers almost the whole width of the breadboard, so only the holes next to the **3v3 side** are free. all wires therefore go to pins on that side. display and joystick sit next to the breadboard on female-male jumper wires.

| part | esp32 pin |
|------|-----------|
| oled vcc / gnd | 3v3 / gnd (via the rails) |
| oled sda / scl | d21 / d19 |
| joystick +5v / gnd | **3v3** / gnd (never 5v / vin) |
| joystick vrx / vry | d4 / d15 |
| fire button | d23 |
| start button | d22 |

each button: one leg to the gpio, the diagonal leg to gnd, no resistors needed. check the pin labels on your oled: some modules are `GND VCC SCL SDA`, others `VCC GND SCL SDA`. if the picture is upside down, set `OLED_FLIP 1`; for a 0.96" ssd1306 display set `OLED_IS_SH1106 0`. if the joystick turns or moves the wrong way, set `JOY_INVERT_X` / `JOY_INVERT_Y` to 1. if forward and turning are swapped, set `JOY_SWAP_XY` to 1.

## what is new in version 2

- three new 24 x 16 levels: the factory, the sewer and the core
- doors, a locked door with a key, gates with switches, crates, cracked walls, exploding barrels, acid and pillars that give cover
- guides: floor arrows, lamps, blinking switches, a compass (top right) and a map (tap start)
- 17 shades made of dot patterns instead of 4
- tuned for the 1.3" sh1106 display: all 132 columns are cleared at start, unchanged rows are skipped, and the display starts again by itself after a loose wire
- dying restarts the level, not the whole game

the display has one fixed colour, so the code can only change the shades, not the colour itself. change them with `SHADE_NEAR`, `SHADE_FAR`, `SHADE_FALLOFF` and `SHADE_SIDE`.

## make your own level

search for `LEVEL1` in `doom_esp32.ino`. every letter is one cell, each level is 24 wide and 16 high, and the outer edge must be solid wall.

| letter | what |
|--------|------|
| `#` `%` `&` | brick, panel and rock wall |
| `D` `L` `G` | door, locked door (key), gate (all switches) |
| `K` `S` | key, switch in a wall |
| `C` `W` | crate (2 shots), cracked wall (3 shots or a barrel) |
| `B` `O` `~` | barrel, pillar, acid |
| `>` `<` `^` `v` `T` | floor arrows and lamp |
| `P` `E` `A` `H` `X` | player, enemy, ammo, medkit, exit |

at most 16 enemies, 20 barrels + pillars + lamps, and 10 doors per level.

## xiao esp32-c6 (400-hole breadboard)

the same sketch also runs on a seeed xiao esp32-c6. in arduino ide pick board **XIAO_ESP32C6** and set **Tools -> USB CDC On Boot: Enabled**. the pins are chosen automatically:

| part | xiao pin |
|------|----------|
| oled sda / scl | d9 / d10 |
| oled vcc / gnd | 3v3 / gnd |
| forward / back | d5 / d4 |
| turn left / right | d3 / d2 |
| fire / start | d1 / d0 |

the esp32-c6 has no hardware float unit, so expect a somewhat lower frame rate than on the wroom-32.

## setup

1. open `doom_esp32.ino` in arduino ide, install the **esp32 by Espressif** boards package, board: **ESP32 Dev Module**, upload. no extra libraries needed.
2. close the serial monitor, it blocks the com port.
3. install python deps (python 3.8+, 3.14 uses pygame-ce automatically):

   ```bash
   pip install -r requirements.txt
   ```

4. find your port and run the bridge:

   ```bash
   python pad_bridge.py            # lists ports
   python pad_bridge.py COM5       # your esp32 port
   python pad_bridge.py COM5 --debug
   ```

## controls

| input | action |
|-------|--------|
| left stick / d-pad up, down | move |
| left stick left, right | strafe |
| right stick x / d-pad left, right | turn |
| r2 / r1 / cross | fire |
| l1 | run |
| cross / options | start / restart |

on the box: joystick = move and turn, skyd = shoot, start = start / hold to run / short press for the map.

## serial packet

6 bytes at 60 hz, 115200 baud: `0xA5, fwd, strafe, turn, buttons, checksum`

- fwd / strafe / turn: int8, -127..127
- buttons: bit0 fire, bit1 start, bit2 run
- checksum: `fwd ^ strafe ^ turn ^ buttons ^ 0x5A`

## tweaks

in the top of `doom_esp32.ino`: `OLED_ADDR`, `OLED_FLIP`, `OLED_IS_SH1106` (1 for 1.3" screens), `OLED_COL_OFFSET` (if the picture is shifted sideways), `OLED_CONTRAST`, `JOY_SWAP_XY`, `SHOW_COMPASS`, `GUN_X`, `I2C_CLOCK` (raise for more fps), `USE_BUTTONS` and the `BTN_*` pins.
