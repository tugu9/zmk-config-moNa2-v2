# ZMK patches

Changes to the ZMK fork (`cormoran/zmk`, `v0.3-branch+dya`) that can't live in this repo's
module code. Apply them to the `zmk` checkout of a west workspace before building:

```sh
git -C zmk checkout -- app/src/hog.c
for p in /path/to/this/repo/patches/*.patch; do git -C zmk apply "$p"; done
```

- `zmk-hog-mouse-flow-control.patch` — over Bluetooth, keeps only one mouse report with the
  radio at a time and merges newer motion into it, so the host never gets two reports in the
  same connection event (those read as speed spikes and make slow trackball movement jumpy).
  Affects the central (right half) only. See the comment in the patch for the trade-off.

The GitHub Actions build (`.github/workflows/build.yml`) applies them automatically after `west update`.
