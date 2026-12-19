# UI Themes

PokéCube ships **15 selectable UI themes** (`UI_THEME_COUNT = 15`), chosen in **Settings → Theme** and persisted in NVS under the key `theme`.

> **What these themes are:** original, **era/device-inspired interpretations** — not exact reproductions of any game interface. Every graphic (chrome bars, grid, icons, the Master Ball/indicators, the Poké Ball) is drawn locally with **TFT primitives**; **no copyrighted image assets** are used or bundled.

## Quick facts

- **NVS key:** `theme` (namespace `storage`). **Default: 1 (Pokedex)** when the key is missing or invalid.
- **Valid values:** `0..14`. Out-of-range or negative values (e.g. `15`, `-1`) are rejected and fall back to **1 (Pokedex)**.
- **Frozen IDs:** **0..3 must never be reordered** — they are frozen for backward compatibility with older firmware. New themes are only ever **appended** at the end.
- **Menu labels** appear in the Theme editor value cell; `GB R-B` is abbreviated to fit the 80 px list value cell. **Log tokens** are the stable ASCII strings printed by `UI: theme=<token>` (all lowercase; `gb-rb` is the only hyphenated token).
- Changing the theme queues the per-key NVS save and triggers **one full redraw** of the current layer; every layer is repainted in the new colors as it is entered.

## Theme table

Colors below are the literal RGB values from `main/pgpemu.c` (`ui_theme_defs[]`), shown as hex. "Chrome" = the accent color of the header/footer bars and selected rows; "Secondary" = `accent2`, used for on-screen separators and the unlock progress fill; "Text" = the foreground on the screen background; "Bar text" = `on_accent`. Classic is the dynamic exception: its foreground and accents follow the GUI color, and its grid/bar-text fields are unused because it has no chrome.

| ID | Menu label | Log token | Era / inspiration | Screen (bg) | Grid | Chrome (accent) | Secondary (accent2) | Text (fg) | Bar text |
|----|-----------|-----------|-------------------|-------------|------|-----------------|---------------------|-----------|----------|
| 0 | Classic | `classic` | Original pre-theme UI | White `#FCFCFC` | `#FCFCFC` (unused) | none (no chrome) | GUI color | GUI color | GUI color (no bars) |
| 1 | Pokedex | `pokedex` | Kanto/Johto Pokédex device (default) | Pale blue `#DCEEF2` | `#C5DDE3` | Red `#C62828` | Blue `#0B5D7E` | Navy `#10263B` | `#FFFFFF` |
| 2 | GB R-B | `gb-rb` | Game Boy DMG + Pokémon Red/Blue hybrid | DMG green `#9BBC0F` | `#8BAC0F` | Red `#C62828` | Blue `#0D47A1` | Dark green `#0F380F` | `#FFFFFF` |
| 3 | GBC | `gbc` | Game Boy Color boot screen | Dark indigo `#241C44` | `#322856` | Purple `#7B1FA2` | Gold `#FFD54A` | Soft white `#F4F1DE` | `#FFFFFF` |
| 4 | DMG | `dmg` | Original Game Boy (DMG) four-shade green | `#9BBC0F` | `#8BAC0F` | `#306230` | `#0F380F` | `#0F380F` | `#C5DE8C` |
| 5 | Red | `red` | Gen I — Pokémon Red | `#FFF7F7` | `#F2D7D7` | `#943A3A` | Green `#008400` | `#181010` | `#FFFFFF` |
| 6 | Blue | `blue` | Gen I — Pokémon Blue | `#F4F8FF` | `#D7E3F4` | Blue `#0000FF` | Red `#B71C1C` | Navy `#10275A` | `#FFFFFF` |
| 7 | Yellow | `yellow` | Gen I — Pokémon Yellow | `#FFFDE7` | `#F0E68C` | Yellow `#E7BD4A` | Blue `#005A8D` | `#181818` | `#181818` |
| 8 | Gold | `gold` | Gen II — Pokémon Gold | `#EAF2FF` | `#CBD9F2` | Dark gold `#846B21` | Red `#E72110` | Blue `#2142AD` | `#FFFFFF` |
| 9 | Silver | `silver` | Gen II — Pokémon Silver | `#EEF0F7` | `#D4D5E2` | Slate `#4A4E69` | Teal `#00637B` | Blue `#2142AD` | `#FFFFFF` |
| 10 | Crystal | `crystal` | Gen II — Pokémon Crystal | Yellow `#FFFF84` | `#E6E66B` | Brown `#734A00` | Blue-slate `#393963` | Brown `#3E2A00` | `#FFFFF0` |
| 11 | Ruby | `ruby` | Gen III — Pokémon Ruby | `#FFF0F0` | `#E8C5C5` | Red `#B71C1C` | Navy `#28356D` | Dark red `#5A1018` | `#FFFFFF` |
| 12 | Sapphire | `sapphire` | Gen III — Pokémon Sapphire | `#EEF1FF` | `#CBD2EE` | Blue `#3D51A7` | Navy `#28356D` | Navy `#28356D` | `#FFFFFF` |
| 13 | Emerald | `emerald` | Gen III — Pokémon Emerald | `#EDF7ED` | `#C9E2C9` | Green `#1B5E20` | Brown `#8A4B00` | Dark green `#174A2C` | `#FFFFFF` |
| 14 | Platinum | `platinum` | Gen IV — Pokémon Platinum databox | Dark `#20242B` | `#303640` | Gray `#5F6B7A` | Lavender `#C5B3E6` | White `#F4F4F4` | `#FFFFFF` |

Every non-Classic theme also draws a subtle **16 px grid** in a slightly darkened bg tone (`grid` color) and uses white bar text (`on_accent`), except **Yellow** (dark `#181818` on its yellow bars), **Crystal** (`#FFFFF0`) and **DMG** (pale green `#C5DE8C`).

## Per-theme notes

- **Classic (0):** the original white background, GUI-color foreground and **no added chrome**. Its palette is preserved exactly; the fixed `PokeCube` title and independent bottom connection status are the intentional branding/layout exceptions to the old top-status text.
- **Pokedex (1, default):** signature **red chrome** (header/footer bars), a **pale blue** gridded screen, **navy** text and **blue** secondary accents. The fixed Home/boot header carries a **drawn Master Ball** on the left and a **red/yellow/green indicator trio** on the right, beside the fixed ASCII `PokeCube` title. The ball has a purple upper half, a symmetric 9×4 white `M`, a light lower half, dark equator/button, and a one-pixel light halo that separates it from the red bar (measured halo/bar contrast 5.112:1; M/purple 6.618:1). Its bbox is x=7..27/y=3..23, leaving a 2 px gap before the title cells. The boot splash keeps its **large drawn Poké Ball** in the center. The lock screen keeps its live icon stats and themed footer bar under the early-release hint, without the Home header decor. Regional Home redraws never intersect the fixed header.
- **GB Red-Blue (2):** a **DMG-green + Red/Blue hybrid** — light DMG-green gridded screen, dark green text, red chrome bars/selected rows, blue secondary accents, white text on the red bars.
- **GBC (3):** a **dark indigo/purple/gold boot-screen interpretation** — dark indigo gridded screen, soft white text, purple chrome, gold secondary accents.
- **DMG (4):** the **four-shade green approximation `#9BBC0F` `#8BAC0F` `#306230` `#0F380F`** — the closest look to the original old Game Boy. (`#9BBC0F` background/light shade, `#8BAC0F` grid, `#306230` chrome, `#0F380F` darkest shade for text/secondary.)
- **Red / Blue / Yellow (5–7):** **Gen I** interpretations — Red with muted red chrome and a green secondary, Blue with pure blue chrome and a red secondary, Yellow with yellow chrome (dark bar text) and a blue secondary.
- **Gold / Silver / Crystal (8–10):** **Gen II** interpretations — Gold (dark-gold chrome, red secondary, blue text), Silver (slate chrome, teal secondary), Crystal (yellow screen, brown chrome, blue-slate secondary).
- **Ruby / Sapphire / Emerald (11–13):** **Gen III** interpretations — Ruby (red chrome, navy secondary), Sapphire (blue chrome/navy text), Emerald (green chrome, brown secondary).
- **Platinum (14):** a **dark Gen IV databox interpretation** — dark charcoal screen, gray chrome, lavender secondary accents, white text. Together with GBC it is one of the **two dark themes**.

## Shared behavior (all themes)

- **GUI color stays meaningful:** it drives the stat values and the session clock as a secondary accent. **Classic** returns the exact legacy color, unchanged. Every **non-Classic** theme preserves the GUI hue but **mixes it toward black (light themes) or white (dark themes: GBC, Platinum) only as much as needed** for readable contrast (approximate 5:1 luminance target, at most 8 mixing steps).
- **Zone-aware separators:** separator lines **on chrome bars** use the bar foreground (`on_accent`); separators **on the screen** use the secondary accent (`accent2`). This keeps both zones readable instead of requiring one color to contrast with light and dark surfaces simultaneously.
- **Chrome geometry:** every non-Classic theme enables chrome (header/footer bars + grid). `draw_theme_chrome()` records the bar geometry of the current layer, and all regional (dirty) redraws go through theme-aware fills that restore the **background + grid + any intersecting bar**, so regional redraws stay **theme/grid/bar correct** with no white flashes or stale pixels. In Classic these fills are exactly the old plain white fill.
- **Regional redraw behavior is unchanged** by the theme expansion: same dirty regions, same coalescing; only the colors follow the active theme.

## Color fidelity notes

- **DMG has no canonical hex.** The original Game Boy's four-shade green palette was never specified as exact RGB values; `#9BBC0F #8BAC0F #306230 #0F380F` is a widely used community approximation, not an authoritative standard.
- **Physical Pokédex plastic has no authoritative hex** either — real devices vary by production run, lighting and aging, so the Pokedex theme colors are an interpretation, not a sampled standard.

## Research / sources

Palette and design references used when choosing the interpretations above (no assets are copied from these; all graphics are drawn locally):

- Game Boy / GBC palette documentation: https://github.com/gbdev/pandocs/blob/master/src/Palettes.md
- GBC boot ROM (boot-screen colors): https://github.com/LIJI32/SameBoy/blob/master/BootROMs/cgb_boot.asm
- Pokémon Red/Blue SGB palettes: https://github.com/pret/pokered/blob/master/data/sgb/sgb_palettes.asm
- Pokémon Yellow SGB palettes: https://github.com/pret/pokeyellow/blob/master/data/sgb/sgb_palettes.asm
- Pokémon Gold disassembly (Gen II palettes): https://github.com/pret/pokegold
- Pokémon Crystal disassembly (Gen II palettes): https://github.com/pret/pokecrystal
- Ruby/Sapphire exterior palette: https://lospec.com/palette-list/pokemon-ruby-sapphire-exterior
- Ruby/Sapphire interior palette: https://lospec.com/palette-list/pokemon-ruby-sapphire-interior
- Emerald sprite/resource reference: https://www.spriters-resource.com/game_boy_advance/pokemonemerald/asset/8367/
- Diamond/Pearl/Platinum Pokétch palettes: https://lospec.com/palette-list/pokemon-dpp-poketch-white ; https://lospec.com/palette-list/pokemon-dpp-poketch-purple ; https://lospec.com/palette-list/pokemon-dpp-poketch-green
- Kanto Pokédex (device design reference): https://pokemon.fandom.com/wiki/Kanto_Pok%C3%A9dex
- Johto Pokédex (device design reference): https://pokemon.fandom.com/wiki/Johto_Pok%C3%A9dex
