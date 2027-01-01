# Pebble appstore listing — Another Timer

Listing material for the Pebble appstore, kept under version control so it is
ready to upload. **Watchapp** listing:
<https://apps.repebble.com/e4942ade58a44968bae74b35>

## Text fields (this directory)

| File | Field |
|---|---|
| `title.txt` | Listing title |
| `category.txt` | Category |
| `description.txt` | Listing description (EN) |
| `source_url.txt` | Source code URL |
| `support_email.txt` | Support email |
| `release_notes/vN.N.N.txt` | Release notes of each version (the listing's "Version information"; up to 2.3.0 reworded from the listing) |

## Assets

- **Icons (committed here):** `icon-144.png` (large) + `icon-80.png` (small),
  rasterized from `resources/icon.svg` by `scripts/create_icons.sh`.
- **Banner** — none here.
- **Screenshots** — unframed, native resolution (200x228). Generated on the emulator
  with `scripts/create_screenshots.sh` (`make create_screenshots`):
  `screenshots/01_main_view.png` ... `05_main_view_one_timer.png`.
  Version-controlled because the main README shows them too.

## Status

2.3.0 is live. The 2.4.0 release notes and the description are drafted, awaiting
manual upload. `screenshots/03_duration_dial_touch.png` still shows the touch dial of 2.3.0.
