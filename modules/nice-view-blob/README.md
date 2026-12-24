# nice!view blob

A quiet status screen for the nice!view: slow metaballs that react to what you do, with battery and
connection in one thin row.

|              | Central half (left)                                        | Peripheral half (right)          |
| ------------ | ---------------------------------------------------------- | -------------------------------- |
| Battery      | Icon. A number takes its place at 20% or less.             | The same, for its own battery    |
| Plugged in   | A bolt in the battery, in place of its level               | The same, for its own cable      |
| Connection   | Five profile dots, big for the active one. None on USB.    | One dot for the link to the left |
| Disconnected | The dot goes hollow and the blobs come apart. They pulse while waiting to pair, and snap together once connected. | They come apart when the left half is out of reach |
| Typing       | Off by default. Can nudge the blobs on each of its own keys | The same                         |
| Layer        | Its name, and its own arrangement of blobs                 | None                             |
| Modifiers    | An icon for each one held                                  | None                             |

The blobs also shrink as the battery empties, down to about half their size. Names and icons are
drawn over them, with a dark edge.

When ZMK goes idle, 30 seconds after the last key by default (`CONFIG_ZMK_IDLE_TIMEOUT`), the blobs
converge into one dot and stand still. The next key bursts them apart. The right half only knows its
own keys, so it can rest while you type on the left, unless the halves are kept in step.

## Keeping the halves in step

With `CONFIG_NICE_VIEW_BLOB_SYNC=y` the right half shows the same blobs as the left: the same drift,
layer arrangement, size, coming apart and resting. The top row still shows each half's own battery
and connection.

- The left half sends its state when something changes, and every 30 seconds while the blobs move,
  as the two clocks run slightly apart. While they rest, only a change is sent.
- The right half only listens every 232 ms to save power, so it follows a change up to a quarter of a
  second late. The slow drift hides that, but a layer change shows it.
- The right half keeps moving while you type on either half, so it uses more battery if you mostly
  type on the left. Its deep sleep still only depends on its own keys.
- When the left half is out of reach, the right one carries on by itself. It glides back into step
  about three seconds after they reconnect.
- Nudges from typing, if turned on, stay on the half you type on.

Flash both halves after changing it. It needs a Bluetooth split, and `CONFIG_NICE_VIEW_BLOB_FPS`
above 0.

## One picture across both halves

With `CONFIG_NICE_VIEW_BLOB_SYMMETRY_ACROSS=y` as well, blobs drift off one screen and onto the
other. The picture is mirrored about the gap, and top to bottom. When idle, the dot sits across the
gap, with half of it on each screen.

- The central half has to be the left one, and the halves have to be kept in step.
- The gap is a pretend 12 pixels. At its real size, blobs would spend most of their time out of
  sight.
- It is more work than a picture for each half. Measured by running the drawing code on a computer,
  with the battery at 80%:

  | Compared with a picture for each half at 24 fps | Drawing | Sent to the panel |
  | ----------------------------------------------- | ------- | ----------------- |
  | Across both, 12 fps                             | 1.2 x   | 1.05 x            |
  | Across both, 24 fps                             | 2 x     | 1.4 x             |

## Use

Add `nice_view_blob` after `nice_view_adapter` in `build.yaml`, for both halves, and set these in
your `.conf`:

```conf
CONFIG_ZMK_DISPLAY=y
CONFIG_ZMK_DISPLAY_STATUS_SCREEN_CUSTOM=y
```

It is written for ZMK v0.3 (LVGL 8).

## Power

The blobs are drawn straight to the panel, past LVGL:

- With four-way symmetry only a quarter of the picture is worked out, and the rest is mirrored. A
  picture across both halves only has its top half mirrored on each.
- Four frames are worked out at a time. Columns that look the same at both ends of that stretch are
  not worked out again in between.
- Only the panel lines that changed are sent, all in one transfer, so the processor sleeps meanwhile.
- A changed line waits one frame before it is sent, so that two changes in a row go out as one.
- `nice_view_blob.conf` raises `CONFIG_ZMK_DISPLAY_TICK_PERIOD_MS`, so that ZMK doesn't wake 100
  times a second for LVGL. Setting it lower again only costs battery.

## Settings

| Option                                    | Type | Default | What it does                                                                                               |
| ----------------------------------------- | ---- | ------- | ---------------------------------------------------------------------------------------------------------- |
| `CONFIG_NICE_VIEW_BLOB_FPS`               | int  | 24      | Frames per second, 0 to 30. The blobs drift at the same speed whatever the value. 0 keeps a still picture. |
| `CONFIG_NICE_VIEW_BLOB_SYMMETRY_FOUR_WAY` | bool | y       | Mirrors the blobs left to right and top to bottom. Set only one of the three symmetries.                   |
| `CONFIG_NICE_VIEW_BLOB_SYMMETRY_ACROSS`   | bool | n       | The same, as one picture over both screens. Needs `CONFIG_NICE_VIEW_BLOB_SYNC`.                            |
| `CONFIG_NICE_VIEW_BLOB_SYMMETRY_NONE`     | bool | n       | Lets the blobs drift freely.                                                                               |
| `CONFIG_NICE_VIEW_BLOB_STYLE_SOLID`       | bool | y       | Solid blobs. Set only one of the three styles.                                                             |
| `CONFIG_NICE_VIEW_BLOB_STYLE_OUTLINE`     | bool | n       | Outlines only.                                                                                             |
| `CONFIG_NICE_VIEW_BLOB_STYLE_HALO`        | bool | n       | Solid blobs with a dithered halo.                                                                          |
| `CONFIG_NICE_VIEW_BLOB_TYPING_GENTLE`     | bool | n       | Each key nudges the blobs. Set only one of the three.                                                      |
| `CONFIG_NICE_VIEW_BLOB_TYPING_STRONG`     | bool | n       | Each key knocks the blobs apart.                                                                           |
| `CONFIG_NICE_VIEW_BLOB_TYPING_OFF`        | bool | y       | Keys leave the blobs alone.                                                                                |
| `CONFIG_NICE_VIEW_BLOB_BATTERY_SIZE`      | bool | y       | Shrinks the blobs as the battery empties.                                                                  |
| `CONFIG_NICE_VIEW_BLOB_LAYER_SEEDS`       | bool | y       | Gives each layer its own arrangement of blobs.                                                             |
| `CONFIG_NICE_VIEW_BLOB_MODIFIERS`         | bool | y       | Shows held modifiers.                                                                                      |
| `CONFIG_NICE_VIEW_BLOB_IDLE_DOT`          | bool | y       | Converges into one dot when idle. Otherwise the blobs freeze where they are.                               |
| `CONFIG_NICE_VIEW_BLOB_SYNC`              | bool | n       | Keeps the blobs on both halves in step. Set it for both.                                                   |
| `CONFIG_NICE_VIEW_BLOB_LIGHT`             | bool | n       | Dark blobs on a light background.                                                                          |

Settings in `config/urchin.conf` apply to both halves. To set them for one half, add
`config/urchin_left.conf` or `config/urchin_right.conf`.

Layer names come from the keymap. The screen fits about seven characters and cuts off the rest.
