# nice!view blob

A quiet status screen for the nice!view: slow metaballs that react to what you do, with battery and
connection in one thin row.

|              | Central half (left)                                        | Peripheral half (right)          |
| ------------ | ---------------------------------------------------------- | -------------------------------- |
| Battery      | Icon. A number takes its place at 20% or less.             | The same, for its own battery    |
| Plugged in   | A bolt in the battery, in place of its level               | The same, for its own cable      |
| Connection   | Five profile dots, big for the active one. None on USB.    | One dot for the link to the left |
| Disconnected | The dot goes hollow, and so do the blobs. They fill in once connected. When idle, a ring stays instead of a dot | The same when the left half is out of reach |
| Pairing      | Ripples spread from a dot while a profile waits for its first device. They stand still when idle | The same ripples, if the halves are kept in step |
| Typing       | Off by default. Can nudge the blobs on each of its own keys | The same                         |
| Layer        | Its name, and its own arrangement of blobs                 | None                             |
| Switching device | The blobs swirl around the middle, back to where they were | The same, if the halves are kept in step |
| Modifiers    | An icon for each one held                                  | None                             |

The blobs also shrink as the battery empties, down to about half their size. Names and icons are
drawn over them, with a dark edge.

When ZMK goes idle, 30 seconds after the last key by default (`CONFIG_ZMK_IDLE_TIMEOUT`), the blobs
converge into one dot and stand still. The next key bursts them apart. The right half only knows its
own keys, so it can rest while you type on the left, unless the halves are kept in step.

Just before deep sleep (`CONFIG_ZMK_SLEEP`), what is left shrinks to a point and vanishes. Each half
does so after its own last key, as that is when it sleeps. If a half is unplugged after a long idle
time, ZMK puts it to sleep at once, without this.

At power-on, a drop from either end falls to the middle, splashes and splits into the blobs. Waking
up from deep sleep is a restart, so it plays then too. The blobs stay hollow until connected.
A half that starts out waiting to pair goes straight to its ripples.

## Keeping the halves in step

With `CONFIG_NICE_VIEW_BLOB_SYNC=y` the right half shows the same blobs as the left: the same drift,
layer arrangement, size, hollowing out, swirling and resting. The top row still shows each half's own battery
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

- With four-way symmetry only a quarter of the picture is worked out, and the rest is mirrored.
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
| `CONFIG_NICE_VIEW_BLOB_SYMMETRY_FOUR_WAY` | bool | y       | Mirrors the blobs left to right and top to bottom. Set only one of the two symmetries.                     |
| `CONFIG_NICE_VIEW_BLOB_SYMMETRY_NONE`     | bool | n       | Lets the blobs drift freely.                                                                               |
| `CONFIG_NICE_VIEW_BLOB_STYLE_SOLID`       | bool | y       | Solid blobs. Set only one of the three styles.                                                             |
| `CONFIG_NICE_VIEW_BLOB_STYLE_OUTLINE`     | bool | n       | Outlines only. Only the top row then shows a lost connection.                                              |
| `CONFIG_NICE_VIEW_BLOB_STYLE_HALO`        | bool | n       | Solid blobs with a dithered halo.                                                                          |
| `CONFIG_NICE_VIEW_BLOB_TYPING_GENTLE`     | bool | n       | Each key nudges the blobs. Set only one of the three.                                                      |
| `CONFIG_NICE_VIEW_BLOB_TYPING_STRONG`     | bool | n       | Each key knocks the blobs apart.                                                                           |
| `CONFIG_NICE_VIEW_BLOB_TYPING_OFF`        | bool | y       | Keys leave the blobs alone.                                                                                |
| `CONFIG_NICE_VIEW_BLOB_BATTERY_SIZE`      | bool | y       | Shrinks the blobs as the battery empties.                                                                  |
| `CONFIG_NICE_VIEW_BLOB_LAYER_SEEDS`       | bool | y       | Gives each layer its own arrangement of blobs.                                                             |
| `CONFIG_NICE_VIEW_BLOB_MODIFIERS`         | bool | y       | Shows held modifiers.                                                                                      |
| `CONFIG_NICE_VIEW_BLOB_IDLE_DOT`          | bool | y       | Converges into one dot when idle. Otherwise the blobs freeze where they are.                               |
| `CONFIG_NICE_VIEW_BLOB_SWIRL`             | bool | y       | Stirs the blobs when you switch Bluetooth device.                                                          |
| `CONFIG_NICE_VIEW_BLOB_SLEEP`             | bool | y       | Shrinks the blobs away just before deep sleep. Needs `CONFIG_ZMK_SLEEP`.                                   |
| `CONFIG_NICE_VIEW_BLOB_DROP`              | bool | y       | Has drops fall in and split into the blobs at power-on.                                                    |
| `CONFIG_NICE_VIEW_BLOB_SYNC`              | bool | n       | Keeps the blobs on both halves in step. Set it for both.                                                   |
| `CONFIG_NICE_VIEW_BLOB_LIGHT`             | bool | n       | Dark blobs on a light background.                                                                          |

Settings in `config/urchin.conf` apply to both halves. To set them for one half, add
`config/urchin_left.conf` or `config/urchin_right.conf`.

Layer names come from the keymap. The screen fits about seven characters and cuts off the rest.
