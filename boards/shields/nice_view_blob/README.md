# nice!view blob

A quiet status screen for the nice!view: slow metaballs, with battery and connection in one thin row.

|              | Central half (left)                                        | Peripheral half (right)          |
| ------------ | ---------------------------------------------------------- | -------------------------------- |
| Battery      | Icon. A number takes its place at 20% or less.             | The same, for its own battery    |
| Connection   | Five profile dots, big for the active one. A plug on USB.  | One dot for the link to the left |
| Disconnected | The dot goes hollow and the blobs come apart.              | The same                         |
| Layer        | Its name, except on the base layer                         | None                             |

The blobs freeze when ZMK goes idle, 30 seconds after the last key by default
(`CONFIG_ZMK_IDLE_TIMEOUT`), and drift again on the next one.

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
| `CONFIG_NICE_VIEW_BLOB_STYLE_OUTLINE`     | bool | n       | Outlines only.                                                                                             |
| `CONFIG_NICE_VIEW_BLOB_STYLE_HALO`        | bool | n       | Solid blobs with a dithered halo.                                                                          |
| `CONFIG_NICE_VIEW_BLOB_LIGHT`             | bool | n       | Dark blobs on a light background.                                                                          |

Settings in `config/urchin.conf` apply to both halves. To set them for one half, add
`config/urchin_left.conf` or `config/urchin_right.conf`.

Layer names come from the keymap. The screen fits about seven characters and cuts off the rest.
