# Effect art

Canonical ids for files in this folder. The UI loads `/static/effects/<id>.svg`, then `<id>.webp` if needed, and falls back to a generated CSS placeholder if the file is missing. When `prefers-reduced-motion: reduce` is set, it prefers `<id>.static.svg` first.

## Id scheme

Ids are lowercase, with no prefix and no family in the name.

| Kind | Id | Example |
|---|---|---|
| Symphony effect | two-digit hex of the effect code (`0`–`233`, `0x00`–`0xe9`) | `c1` = 7-Color Jump (`0xc1`); `00` = Auto Play |
| DIY pattern mode | `diy-{mode}` for every built-in DIY mode | `diy-8` = Reverse chase; `diy-10` = Build-up (there is no `diy-9`) |
| Twinkle | `twinkle` | `twinkle` |

The code does not rename files to match internal names. Map the other way if needed (`code` → `f"{code:02x}"`, DIY mode → `f"diy-{mode}"`).

`manifest.json` lists every shipped id (name, family, byte sizes).

## Files

For each id `<id>`:

1. `<id>.static.svg` — still frame; used when the user prefers reduced motion
2. `<id>.svg` — preferred animated thumbnail (SVG animation, no JavaScript). The animated files use SVG animation and presentation attributes, with no `<style>` blocks. When `prefers-reduced-motion: reduce` is set, the UI loads the static file instead.
3. `<id>.webp` — optional raster fallback (not shipped)
4. Generated CSS fallback if nothing loads

## Size and format

- Display slot: **96×64 CSS pixels**. Source SVGs use `viewBox="0 0 96 64"` at 96×64.
- Raster (`.webp`) source, if added, should be **192×128** (2×).
- Max file size: about **50 KB** per asset (current SVGs are all under 42 KB).
- Background: **transparent**. The UI is dark; art should read on a dark field.
- No text in the thumbnail (the name sits next to the slot).

## Coverage

There are **234** symphony effects (`00`–`e9`, no gaps), **10** DIY modes (`diy-0`…`diy-8`, `diy-10`), and **`twinkle`** — **245** ids, each with an animated SVG and a `.static.svg`.


## Symphony ids by family

### Jump (`jump`)

- `c1` — 7-Color Jump
- `c2` — R-G-B Jump
- `c3` — Y-C-P Jump
### Strobe / flash (`strobe`)

- `c4` — 7-Color Strobe
- `c5` — R-G-B Strobe
- `c6` — Y-C-P Strobe
### Fade / transition (`fade`)

- `03` — 7-Color Trans
- `04` — 7-Color Trans Back
- `05` — R-G-B Trans
- `06` — R-G-B Trans Back
- `07` — Y-C-P Trans
- `08` — Y-C-P Trans Back
- `09` — 6-Color to Red
- `0a` — 6-Color to Red Back
- `0b` — 6-Color to Green
- `0c` — 6-Color to Green Back
- `0d` — 6-Color to Blue
- `0e` — 6-Color to Blue Back
- `0f` — 6-Color to Cyan
- `10` — 6-Color to Cyan Back
- `11` — 6-Color to Yellow
- `12` — 6-Color to Yellow Back
- `13` — 6-Color to Purple
- `14` — 6-Color to Purple Back
- `15` — 6-Color to White
- `16` — 6-Color to White Back
- `c7` — 7-Color Gradual
- `c8` — R-Y Gradual
- `c9` — R-P Gradual
- `ca` — G-C Gradual
- `cb` — G-Y Gradual
- `cc` — B-P Gradual
- `e5` — Colorful gradient
- `e6` — Colorful transition
- `e7` — Red-purple transition
- `e8` — Yellow-white transition
- `e9` — Yellow-orange transition
### Marquee / race (`marquee`)

- `4d` — 7-Color Race
- `4e` — 7-Color Race Back
- `4f` — R-G-B Race
- `50` — R-G-B Race Back
- `51` — Y-C-P Race
- `52` — Y-C-P Race Back
- `cd` — Red Marquee
- `ce` — Green Marquee
- `cf` — Blue Marquee
- `d0` — Yellow Marquee
- `d1` — Cyan Marquee
- `d2` — Purple Marquee
- `d3` — White Marquee
### Running / chase (`running`)

- `59` — Red Running
- `5a` — Red Run Back
- `5b` — Green Running
- `5c` — Green Run Back
- `5d` — Blue Running
- `5e` — Blue Run Back
- `5f` — Yellow Running
- `60` — Yellow Run Back
- `61` — Cyan Running
- `62` — Cyan Run Back
- `63` — Purple Running
- `64` — Purple Run Back
- `65` — White Running
- `66` — White Run Back
- `67` — 7-Color Running
- `68` — 7-Color Run Back
- `69` — R-G-B Running
- `6a` — R-G-B Run Back
- `6b` — Y-C-P Running
- `6c` — Y-C-P Run Back
- `6d` — B-P-C-Y Running
- `6e` — B-P-C-Y Run Back
- `6f` — B-G-C-Y Running
- `70` — B-G-C-Y Run Back
- `71` — Red-Dot in White Running
- `72` — Red-Dot in White Run Back
- `73` — Green-Dot in Red Running
- `74` — Green-Dot in Red Run Back
- `75` — Blue-Dot in Green Running
- `76` — Blue-Dot in Green Run Back
- `77` — Yellow-Dot in Blue Running
- `78` — Yellow-Dot in Blue Run Back
- `79` — Cyan-Dot in Yellow Running
- `7a` — Cyan-Dot in Yellow Run Back
- `7b` — Purple-Dot in Cyan Running
- `7c` — Purple-Dot in Cyan Run Back
- `7d` — White-Dot in Purple Running
- `7e` — White-Dot in Purple Run Back
- `7f` — White-Dot in Red Running
- `80` — White-Dot in Red Run Back
- `81` — 7-Color in Red Running
- `82` — 7-Color in Red Run Back
- `83` — 7-Color in Green Running
- `84` — 7-Color in Green Run Back
- `85` — 7-Color in Blue Running
- `86` — 7-Color in Blue Run Back
- `87` — 7-Color in Yellow Running
- `88` — 7-Color in Yellow Run Back
- `89` — 7-Color in Cyan Running
- `8a` — 7-Color in Cyan Run Back
- `8b` — 7-Color in Purple Running
- `8c` — 7-Color in Purple Run Back
- `8d` — 7-Color in White Running
- `8e` — 7-Color in White Run Back
- `a7` — Green-Dot in Blue Running
- `a8` — Green-Dot in Blue Run Back
- `a9` — Green-Dot in Red Running
- `aa` — Green-Dot in Red Run Back
- `ab` — Red-Dot in Blue Running
- `ac` — Red-Dot in Blue Run Back
- `ad` — Cyan-Dot in Yellow Running
- `ae` — Cyan-Dot in Yellow Run Back
- `af` — Yellow-Dot in Purple Running
- `b0` — Yellow-Dot in Purple Run Back
- `b1` — White-Dot in Yellow Running
- `b2` — Yellow-Dot in Purple Run Back
- `b3` — Yellow-Dot in White Running
- `b4` — White-Dot in Yellow Run Back
### Tail (`tail`)

- `17` — 7-Color Tail
- `18` — 7-Color Tail Back
- `19` — Red Tail
- `1a` — Red Tail Back
- `1b` — Green Tail
- `1c` — Green Tail Back
- `1d` — Blue Tail
- `1e` — Blue Tail Back
- `1f` — Yellow Tail
- `20` — Yellow Tail Back
- `21` — Cyan Tail
- `22` — Cyan Tail Back
- `23` — Purple Tail
- `24` — Purple Tail Back
- `25` — White Tail
- `26` — White Tail Back
### Running water (`water`)

- `27` — 7-Color Water
- `28` — 7-Color Water Back
- `29` — R-G-B Water
- `2a` — R-G-B Water Back
- `2b` — Y-C-P Water
- `2c` — Y-C-P Water Back
- `2d` — R-G Water
- `2e` — R-G Water Back
- `2f` — G-B Water
- `30` — G-B Water Back
- `31` — Y-B Water
- `32` — Y-B Water Back
- `33` — Y-C Water
- `34` — Y-C Water Back
- `35` — C-P Water
- `36` — C-P Water Back
- `37` — White Water
- `38` — White Water Back
- `d6` — Orange red dark bright dark filtered running water
- `d7` — Yellow green dark bright dark filtered running water
- `d8` — Green dark bright dark filtered running water
- `d9` — Green blue dark bright dark filtered running water
- `da` — Blue dark bright dark filtered running water
- `db` — Purple dark light dark filtered running water
- `dc` — Red dark bright dark filtered running water
### Flow (`flow`)

- `8f` — W-R-W Flow
- `90` — W-R-W Flow Back
- `91` — W-G-W Flow
- `92` — W-G-W Flow Back
- `93` — W-B-W Flow
- `94` — W-B-W Flow Back
- `95` — W-Y-W Flow
- `96` — W-Y-W Flow Back
- `97` — W-C-W Flow
- `98` — W-C-W Flow Back
- `99` — W-P-W Flow
- `9a` — W-P-W Flow Back
- `9b` — R-W-R Flow
- `9c` — R-W-R Flow Back
- `9d` — G-W-G Flow
- `9e` — G-W-G Flow Back
- `9f` — B-W-B Flow
- `a0` — B-W-B Flow Back
- `a1` — Y-W-Y Flow
- `a2` — Y-W-Y Flow Back
- `a3` — C-W-C Flow
- `a4` — C-W-C Flow Back
- `a5` — P-W-P Flow
- `a6` — P-W-P Flow Back
### Wave (`wave`)

- `53` — 7-Color Wave
- `54` — 7-Color Wave Back
- `55` — R-G-B Wave
- `56` — R-G-B Wave Back
- `57` — Y-C-P Wave
- `58` — Y-C-P Wave Back
### Flush (wipe) (`flush`)

- `b5` — 7-Color Flush
- `b6` — 7-Color Flush Back
- `b7` — R-G-B Flush
- `b8` — R-G-B Flush Back
- `b9` — Y-C-P Flush
- `ba` — Y-C-P Flush Back
- `bb` — 7-Color Flush Close
- `bc` — 7-Color Flush Open
- `bd` — R-G-B Flush Close
- `be` — R-G-B Flush Open
- `bf` — Y-C-P Flush Close
- `c0` — Y-C-P Flush Open
### Opening & closing (`open_close`)

- `39` — 7-Color Close
- `3a` — 7-Color Open
- `3b` — R-G-B Close
- `3c` — R-G-B Open
- `3d` — Y-C-P Close
- `3e` — Y-C-P Open
- `3f` — Red Close
- `40` — Red Open
- `41` — Green Close
- `42` — Green Open
- `43` — Blue Close
- `44` — Blue Open
- `45` — Yellow Close
- `46` — Yellow Open
- `47` — Cyan Close
- `48` — Cyan Open
- `49` — Purple Close
- `4a` — Purple Open
- `4b` — White Close
- `4c` — White Open
- `d5` — Special seven-color opening at 25 point
### Stacking (`stacking`)

- `dd` — Seven-color stacking
- `de` — Orange stacking
- `df` — Yellow-green stacking
- `e0` — Green stacking
- `e1` — Cyan-blue stacking
- `e2` — Blue stacking
- `e3` — Purple stacking
- `e4` — Red stacking
### Other (`other`)

- `00` — Auto Play
- `01` — Magic Forward
- `02` — Magic Back
- `d4` — 7-Color Energy

## DIY and twinkle

- `diy-0` — Static
- `diy-1` — Breathe
- `diy-2` — Strobe
- `diy-3` — Positive flow
- `diy-4` — Reverse flow
- `diy-5` — Closing flow
- `diy-6` — Opening flow
- `diy-7` — Chase
- `diy-8` — Reverse chase (untested)
- `diy-10` — Build-up
- `twinkle` — Twinkle (experimental)

## All symphony ids (one line)

```
00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10 11 12 13 14 15 16 17 18 19 1a 1b 1c 1d 1e 1f 20 21 22 23 24 25 26 27 28 29 2a 2b 2c 2d 2e 2f 30 31 32 33 34 35 36 37 38 39 3a 3b 3c 3d 3e 3f 40 41 42 43 44 45 46 47 48 49 4a 4b 4c 4d 4e 4f 50 51 52 53 54 55 56 57 58 59 5a 5b 5c 5d 5e 5f 60 61 62 63 64 65 66 67 68 69 6a 6b 6c 6d 6e 6f 70 71 72 73 74 75 76 77 78 79 7a 7b 7c 7d 7e 7f 80 81 82 83 84 85 86 87 88 89 8a 8b 8c 8d 8e 8f 90 91 92 93 94 95 96 97 98 99 9a 9b 9c 9d 9e 9f a0 a1 a2 a3 a4 a5 a6 a7 a8 a9 aa ab ac ad ae af b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 ba bb bc bd be bf c0 c1 c2 c3 c4 c5 c6 c7 c8 c9 ca cb cc cd ce cf d0 d1 d2 d3 d4 d5 d6 d7 d8 d9 da db dc dd de df e0 e1 e2 e3 e4 e5 e6 e7 e8 e9
```
