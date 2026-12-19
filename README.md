# Armor HUD for Minecraft Bedrock

A native Armor HUD mod for Minecraft Bedrock Edition (LeviLauncher preloader, target 1.26.70.X) that mirrors the options, defaults and look of [uku3lig/armor-hud](https://github.com/uku3lig/armor-hud).

- One **Armor HUD** module with the same three option tabs as uku: **Style**, **Position** and **Warning**.
- Four armor slots in a single widget with vanilla-style item rendering (enchant glint, armor trims, dyed leather and custom armor/items).
- Vanilla durability bars on armor pieces, plus Bar / Numeric / Percentage durability display.
- Off-hand durability text and low-durability warning; optional main-hand durability text with an outline above the selected hotbar slot.
- Warning icon with configurable bobbing, configurable durability thresholds and a code-generated breaking sound.
- No resource pack and no external texture files. All slot styles and empty armor-slot icons use the game's own built-in UI textures through the old fast native image method. **Rounded Corners** and **Rounded** reuse the built-in hotbar slot textures, sliced with UVs and trimmed at the outer corners so they look rounded. The 8x8 warning icon is generated from C++ pixel data and registered once as an overlay image, so it does not slow the HUD down.
- Handles existing config files from the old split `Armor` / `Hands` modules automatically.

## Options (defaults match uku3lig/armor-hud)

**Style**

| Option | Default | Values |
|---|---|---|
| Enabled | On | On / Off |
| Style | Hotbar | Hotbar, Rounded Corners, Rounded, None |
| Show Widget | Not Empty | Always, If Any Present, Not Empty, Damaged Pieces |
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
| Play Breaking Sound | On | On / Off |
| Show Warning | On | On / Off |
| Icon Bob Intensity | 3 | 0..20 |
| Min Durability | 20 | 0..1000 |
| Min Durability | 0.1 | 0..1 (fraction; 0.1 = 10%) |

## Bedrock notes

- Slots use the old layout method: 20 x 22 GUI-unit cells, item icons 16 x 16 at inset (2, 3), 20 px horizontal step and 22 px vertical step. Hotbar style draws each cell with Bedrock's built-in hotbar textures and end caps. Rounded Corners trims the outer corners of the first and last hotbar cells. Rounded builds one continuous rounded bar from the hotbar texture, with the middle band stretched along the strip.
- The widget is anchored to Bedrock's touch hotbar geometry (9 slots + `...` button, 203 x 22 GUI units) while preserving uku's spacing and offsets relative to the hotbar.
- Main-arm layout assumes right-handed (Bedrock default).
- Spectator / HUD-hidden checks are not available through the Bedrock APIs used here; the HUD is shown only on the HUD screen, not in the inventory, pause menu or chat.
- The breaking sound is generated in code and played through OpenSL ES. It does not use the Java mod's OGG file.

## Build

```sh
xmake f -y -p android -a arm64-v8a -m release --ndk=<ndk-path>
xmake -y
```

The build produces `build/android/arm64-v8a/release/ArmorDurabilityStatus.mcmod` (and `libArmorDurabilityStatus.so`).

## Credits

- Option set, layout logic, defaults and warning icon pixel art are based on [uku3lig/armor-hud](https://github.com/uku3lig/armor-hud) (MIT).
- Maintained by EventCoreMc.
