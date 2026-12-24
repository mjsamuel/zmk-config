# zmk-config
Keyboard layout for my [urchin](https://github.com/duckyb/urchin):

<!-- keymap: drawn by keymap-diagram/draw.py -->
<p>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./keymap-diagram/images/default-dark.svg">
  <img src="./keymap-diagram/images/default-light.svg" alt="Default layer">
</picture>
</p>

<p>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./keymap-diagram/images/lower-dark.svg">
  <img src="./keymap-diagram/images/lower-light.svg" alt="Lower layer">
</picture>
</p>

<p>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./keymap-diagram/images/raise-dark.svg">
  <img src="./keymap-diagram/images/raise-light.svg" alt="Raise layer">
</picture>
</p>

<p>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="./keymap-diagram/images/adjust-dark.svg">
  <img src="./keymap-diagram/images/adjust-light.svg" alt="Adjust layer">
</picture>
</p>
<!-- /keymap -->

## What's where

| Path                                                 | What it is                                                    |
| ---------------------------------------------------- | ------------------------------------------------------------- |
| [`config/`](./config)                                | The keymap, settings and ZMK version                          |
| [`build.yaml`](./build.yaml)                         | Which firmware files to build                                 |
| [`modules/nice-view-blob/`](./modules/nice-view-blob) | The blob display for the nice!view                           |
| [`zephyr/`](./zephyr)                                | Tells ZMK where to find that display                          |
| [`keymap-diagram/`](./keymap-diagram)                | Draws the pictures above. A workflow runs it after each push  |
| [`hardware/`](./hardware)                            | Files to 3D print: the case, the keycaps and the screen cover |
