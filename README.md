# Tattva

An ambient synth for the Teenage Engineering OP–XY, built with the unofficial
[Open-XY SDK](https://github.com/etcetc000/open-xy). Four elements (gust, rain,
surf and fire) play around the notes you hold and set off chimes, bells or glass
tuned to those notes. Everything is synthesised in code: no samples.

*Tattva* is Sanskrit for "element".

## How it plays

- **Press a key:** a chime rings at once and the elements swell in.
- **Hold:** gusts swing the clapper into short runs of hits on neighbouring
  tubes, raindrops tap, waves swell, fire pops clink. The chimes ring the notes
  you hold, sometimes an octave up, and a tube struck again keeps ringing.
- **Release:** everything rings out. Set a long amp release on the OP–XY for
  natural tails.
- **Chords:** one set of weather plays for the whole chord; the newest note
  carries it, crossfading from the previous one.

## Controls

Press any encoder to switch pages.

| Page 1: elements | Page 2: chimes |
| --- | --- |
| **Gust**: wind strength; how hard the chimes swing and are struck | **Type**: chime / bell / glass |
| **Rain**: drizzle to downpour; drops tap the chimes | **Catch**: how readily the elements set off the chimes |
| **Surf**: distant waves to close crashes | **Ring**: short ping to long natural decay |
| **Fire**: crackle, hiss and dust; pops clink the chimes | **Chimes**: chime volume |

All eight can be LFO destinations. Presets: Rain Chimes, Gale, Shore Bells,
Hearth Glass, Monsoon.

The screen shows the chimes as pendulums swinging in the wind, flashing when
struck and fading as they ring, in front of rain, surf and fire.

## Build

With the Open-XY SDK (tested with 0.0.2 on OP–XY OS 1.2.1):

```sh
python sdk.py test --machine path/to/tattva
python sdk.py kit --personal --stock-os <your stock os.ldr> --machine path/to/tattva --out <folder>
```

See the SDK's documentation for the toolchain, the builder and installation.
Firmware is always built from your own OP–XY's OS; no OS is distributed here.

## Notes

- Output is mono, as for every Open-XY synth: use the OP–XY's effects for space.
- CPU use on the device has not been formally measured. The SDK's host estimate
  is above its 15,000-instruction aim at the busiest settings; if you hear
  dropouts with several voices, lower Ring or Catch.
- Unofficial and experimental, like all Open-XY machines. Not affiliated with
  or endorsed by Teenage Engineering.

## Licence

MIT, see [LICENSE](LICENSE). By Colors In Space.
