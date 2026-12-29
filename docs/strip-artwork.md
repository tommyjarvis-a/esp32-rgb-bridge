# Strip art (optional)

The Pattern Designer draws each Ecoeve puck on a canvas: a clear rounded-square housing tinted by the LED,
a round lens, the white ribbon, and a soft glow and wall wash when lit. No image is needed.

To use artwork for the housing instead, add the file here and name it in `manifest.json`:

```json
{ "puck": "puck.svg" }
```

- Square, transparent, drawn face-on; it is scaled to the puck size (about 12–40 CSS px).
- The lens and glow are still drawn by the canvas on top, so leave the lens area clear.
- Only files listed in the manifest are requested (no 404s); `null` keeps the canvas fallback.
