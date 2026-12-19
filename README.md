# Event's Armor Hud

Event's Armor Hud (`events_armor_hud`) is a native Armor HUD mod for Minecraft Bedrock Edition (LeviLauncher preloader, target 1.26.70.X) that mirrors the options, defaults and look of [uku3lig/armor-hud](https://github.com/uku3lig/armor-hud).

- One **Armor HUD** module with three option tabs: **Background**, **Position** and **Warning**.
- Four armor slots in a single widget with vanilla-style item rendering (enchant glint, armor trims, dyed leather and custom armor/items).
- Flat pixel durability bars on armor pieces in all 14 states (hidden at full durability, then 13 px down to 1 px, and the 0 px empty black track just before breaking), built from code-drawn rectangles with the reference colors and 13x2 texture (colored top row, black track), plus Bar / Numeric / Percentage durability display.
- Off-hand durability text and low-durability warning; optional main-hand durability text with an outline above the selected hotbar slot.
- Warning icon with configurable bobbing and configurable durability thresholds.
- No resource pack and no external texture files. All slot styles and empty armor-slot icons use the game's own built-in UI textures through the old fast native image method. **Offhand Slot** reuses the built-in hotbar slot textures in the middle, plus rounded corners drawn in code from the Java offhand slot pixel data. The warning icon (rounded bright-red badge with a dark-red field and a white exclamation mark, 32 x 32 art pixels in the 8 x 8 GUI-unit box) and the 13x2 durability bars are drawn from code as pixel-snapped overlay rectangles, so they stay crisp when the icon bobs and need no image files. The icon art is a code copy of `assets/warning_art.png`, which is only a design reference and is not loaded at runtime.
- Handles existing config files from the old split `Armor` / `Hands` modules automatically.

## Options (defaults match uku3lig/armor-hud)

**Background**

| Option | Default | Values |
|---|---|---|
| Enabled | On | On / Off |
| Background | Hotbar | Hotbar, Offhand Slot, None |
| Collapsing slots | On | On (Not Empty) / Off (Always) |
| Offhand Slot | Adhere | Always Ignore, Adhere, Always Leave Space |
| Durability Display | Bar | Bar, Numeric, Percentage |
| Reversed | Off | On / Off |
| Show Icons | On | On / Off |
| Show Offhand Durability | On | On / Off |
| Show Main Hand Durability | Off | On / Off |
| Toggle Armor Hud | Unbound | Keybind |

**Position**

| Option | Default | Values |
|---|---|---|
| Anchor | Hotbar | Top Center, Top, Vertical Center, Bottom, Hotbar |
| Side | Left | Left, Right |
| Orientation | Horizontal | Horizontal, Vertical |
| X Offset | 0 | -1000..1000 |
| Y Offset | 0 | -1000..1000 |

**Warning**

| Option | Default | Values |
|---|---|---|
| Show Warning | On | On / Off |
| Icon Bob Intensity | 3 | 0..20 |
| Min Durability | 20 | 0..1000 |
| Min Durability | 0.1 | 0..1 (fraction; 0.1 = 10%) |

## Bedrock notes

- Slots use the old layout method: 20 x 22 GUI-unit cells, item icons 16 x 16 at inset (2, 3), 20 px horizontal step and 22 px vertical step. Hotbar style draws each cell with Bedrock's built-in hotbar textures and end caps, with lowered opacity so the slots are more see-through. Offhand Slot draws sliced hotbar cells with rounded 3 px corner caps from Minecraft Java's offhand slot pixels, keeps Java's own texture opacity (dark rounded outline, light bevel and translucent center), and draws the caps as batched overlay rectangles instead of per-pixel native calls so it stays fast.
- Durability bars are 13 x 2 GUI units at item offset (2, 13). They use the 14 color/width states from the reference bar strip and are drawn as pixel-snapped overlay rectangles on top of the item icons (colored top row, black track).
- The widget is anchored to Bedrock's touch hotbar geometry (9 slots + `...` button, 203 x 22 GUI units) while preserving uku's spacing and offsets relative to the hotbar.
- X and Y offsets move the widget for every anchor, including the default Hotbar anchor.
- Main-arm layout assumes right-handed (Bedrock default).
- Spectator / HUD-hidden checks are not available through the Bedrock APIs used here; the HUD is shown only on the HUD screen, not in the inventory, pause menu or chat.

## Build

```sh
xmake f -y -p android -a arm64-v8a -m release --ndk=<ndk-path>
xmake -y
```

The build produces `build/android/arm64-v8a/release/eah-<armor_hud_version>-<minecraft_version>.mcmod` (for example `eah-1.0.0-beta-1.26.70.X.mcmod`), which contains `libEventsArmorHud.so`.

## Credits

- Option set, layout logic and defaults are based on [uku3lig/armor-hud](https://github.com/uku3lig/armor-hud) (MIT).
- Maintained by EventCoreMc.
