# Button prompts

Goal: keep the original button mapping (by position: the Wii U's A is the right face button, Xbox B) but draw
the game's prompts with the Xbox label of the button at that position, letters only:

| Game button | Position | Prompt shows |
|---|---|---|
| A | right | B |
| B | bottom | A |
| X | top | Y |
| Y | left | X |

Wind Waker HD's Button prompts (upstream `button_glyphs.cpp`) restyle at draw time through Wind Waker's hooks; only
its art (`button_glyph_art.h`) carries over.

## Where TP HD's 2D textures come from

TP HD keeps the Wii version's 2D layouts (`content/res/LayoutRevo/*R.arc`, plus some from `res/Layout`) and
gives each texture an HD replacement in the archive's `.pack.gz` (a `TMPK` bundle of GTX textures). The HD path
is built per texture by `02B889F4` (hooked in `runtime/src/button_prompts.cpp`):

    (char* out, const char* archive_path, entry names...) -> "/tex/<archive path after /res/>/<dir>/<name>.bti.gtx"

with the prefix `"/tex/"` (`100AFBF0`; `"/geo/"`, `100AFBF8`, for models), the formats `"/%s/%s.%s"`
(`100AFC00`) / `"/%s/%s/%s.%s"` (`100AFC0C`) and the extension `"gtx"` (`100AFBE8`; `"gmx"`, `100AFBEC`). It runs
once per texture when an archive is mounted, so a texture handed out under another name is the one the game
draws wherever it uses it. `TPHD_TEX_TRACE=1` logs each HD path built.

## Button textures seen (title, Ordon Spring, Ordon Village, menus; 1,608 HD paths)

- **HUD** (`LayoutRevo/main2DR.arc`): `tt_zelda_button_{a,b,x,y}_text`, `tt_zelda_button_{x,y,r}_base`,
  `tt_zelda_button_ab_maru`, `tt_zelda_button_a_8ia`, `im_b_button_01`, `im_back_button`,
  `im_zelda_{+,-}button_text_00`, `tr_{a,b,x,y,l,r,zl,zr}_btn_*` (`a` 00/01, `b` 00/03, `x` 00/01, `y` 00/01),
  `tr_cross_btn`, `tr_rstick_00`, `minmap_buttons`, `tt_zelda_revo_kakubutton_48_8ia_00`,
  `tt_zelda_revo_maru_button_64_8ia_01`.
- **Buttons layout** (`buttonR.arc`): `tt_zelda_button_{a,b}_text`, `_a_8ia`, `_ab_maru`, `im_b_button_01`, Wii
  Remote / Nunchuk art (`tt_revocon_01`, `tt_nunchaku_*`, `im_zelda_button_c_text_*`, `im_z_button_02`).
- **Menus**: Collection (`clctresR`), field and dungeon maps (`fmapresR`, `dmapresR`, `gamepad_*mapresR`),
  item info (`itmInfResR`) reuse `tt_zelda_button_a_8ia`, `tt_zelda_button_b_text`, `im_b_button_01`, and have
  generic `button1`/`button2` (plus `button1b`/`button2b`, `floorbutton*`, `btnl`).
- **Item ring** (`ringresR`): HD icons `btn_a`, `btn_x`, `btn_y`, `btn_r`, `btn_zl`; no `btn_b`.
- **Messages** (`msgres00R`): only `button1`/`button2` and button bases; inline button icons in message text
  are likely glyphs of the font texture (`Fontus/fontres.arc` -> `rodan_b_24_22.bfn.gtx`). Not confirmed.

## What the Xbox style swaps (button_prompts.cpp)

Controls -> Prompts -> Xbox (`button_prompts` in controls.json; `TPHD_BUTTON_PROMPTS=xbox` for one start) hands each of these textures out under the name of the letter of the controller button bound to it
(`PromptStyle::buttons`); with the default bindings that is its partner below. The style is fixed when the game loads its
first HD texture (the HUD's archive loads at boot), so a change applies at the next start.

| Pair | Checked |
|---|---|
| `tr_a_btn_00` <-> `tr_b_btn_00`, `tr_a_btn_01` <-> `tr_b_btn_03` | HUD diamond and action button, menus' Confirm/Back, message Next, map zoom, Collection Back |
| `tr_x_btn_00` <-> `tr_y_btn_00`, `tr_x_btn_01` <-> `tr_y_btn_01` | HUD diamond, item ring (diamond and Set item) |
| `tt_zelda_button_x_text` <-> `tt_zelda_button_y_text` | boots and draws; no screen seen uses it |

`tt_zelda_button_a_text` <-> `tt_zelda_button_b_text` is left out: with it the game stops at boot on a null pointer
(guest 02B88C84, reading the swapped texture's data), so the two differ; no HD prompt seen uses them. Checked with
the title screen, Ordon Spring and Village, the item ring, field map and Collection (frame captures, Linux).

## Not covered

- Textures with no partner (`tt_zelda_button_a_8ia`, `im_b_button_01`, the ring's `btn_a`/`btn_x`/`btn_y`) stay
  as they are; none showed up on the screens checked.
- Button icons inside message text, if the game has any: none seen yet (likely font glyphs, `rodan_b_24_22.bfn`).
- Screens not visited yet (fishing, letters, minigames, the GamePad screen's own layouts).

## Icons in message text

A message shows a button inline with a BMG escape: 0x1A, length 5, group 0, type 0x000A (A), 0x000B (B), 0x000F (X)
or 0x0010 (Y); the HD-only icons (ZL, ...) are group 7. These icons are not relabelled by the texture swap above:
A and B can't be swapped as textures, and the X/Y swap does not reach message text (the wolf's senses line still
showed X). So with the Xbox style the runtime serves the message archives (`res/Msg*/bmgres*.arc`, every language)
with A <-> B and X <-> Y exchanged (`mods/prompt_messages.cpp`, switched on in main.cpp, called by the mod manager
before content replacements start). Each archive is decompressed (Yaz0), only those escapes inside BMG DAT1
sections change (the text is walked escape by escape; UTF-16 BMGs, which TP HD doesn't ship, are skipped), and the
copy is written back as literal-only Yaz0 into the mod cache (`ModManager/Cache/xbox-prompts-3/`), once. A content
mod that replaces a message archive wins. The style is fixed for the session, as for the textures: a change in the
Controls tab applies at the next start.

## PlayStation shapes

Controls -> Prompts -> PlayStation (`TPHD_BUTTON_PROMPTS=playstation`; Coloured face buttons, `button_colours` in
controls.json, or `TPHD_BUTTON_PROMPT_COLOURS=0|1`; Shoulder names) redraws the icons instead of swapping them: each Wii U
face button's icons show the shape of the controller button bound to it (Cross bottom, Circle right, Square left,
Triangle top: by position A is Circle, by label A is Cross), and the L/R/ZL/ZR plates read L1/R1/L2/R2.

`mods/prompt_textures.cpp` rewrites the packs holding the icons, `res/LayoutRevo/main2DR.pack.gz` (HUD, menus,
message Next and the message text icons `font_*`) and `ringresR.pack.gz` (item ring), into the mod cache
(`ModManager/Cache/prompt-icons-1/<look>/`) once, and the content replacements serve them (a content mod's own
pack wins). Each icon is untiled, redrawn by `prompt_art.cpp` and tiled again: the game's letter is found as the
darkest part of the cap, painted out from the cap around it, and the shape (Wind Waker HD's `button_glyph_art.h`)
or the shoulder name is drawn at its place, size and stroke weight, in the letter's ink or the shape's colour.
Icons stored as intensity and alpha (R8G8) become RGBA8 when they gain colour, with their surface and texture
registers worked out again. Message text needs no change: its A/B/X/Y escapes draw `font_00`..`font_03`, which are
redrawn like the rest.

| Texture | Where | Redrawn as |
|---|---|---|
| `tr_{a,b,x,y}_btn_*` | HUD buttons and action, menus' Confirm/Back, message Next | shape |
| `font_00`..`03`, `font_40`..`42` | A/B/X/Y in message text (Collection item notes) | shape |
| `tt_zelda_button_{a,b,x,y}_text` | letters on a separate cap (none seen in HD screens) | white shape |
| `btn_a`, `btn_x`, `btn_y` (ringresR) | item ring | shape |
| `tr_{l,r,zl,zr}_btn_*`, `font_04`..`06`, `font_37`, `font_59`, `btn_r`, `btn_ZL` | shoulder icons | L1/R1/L2/R2 |

The look comes from Wind Waker HD's `input_map::prompt_style`, cut down by `button_prompts::drawable` to what TP HD
draws (no GameCube or keyboard look, Xbox colours, coloured action text or LB/RB/LT/RT; the Prompts page does not
offer them). main.cpp loads the controls before the mods start so the look is known when the packs are made; the
pad family is not known yet then, so Automatic gives the game's look (by label: Xbox letters) unless a choice is
saved. The settings overlay confirms and goes back with the controller inputs bound to the Wii U's A and B
(`input_map::face_input`, `overlay_face_nav_test`).

Checked (Linux, frame dumps): Choose a Quest Log's Confirm/Back, the HUD action button and diamond, message Next,
the dungeon map's Zoom in/Back, Collection's Back/Equip and its item notes ("Swing with B or sheathe with A",
"Defend against attacks with ZL"), PlayStation by position and by label, Xbox and Original, from controls.json.

Not covered: the HUD diamond keeps the Wii U's places (by label, Cross is drawn on the right where the Wii U's A
sits); the look is fixed for the session; `res/Layout` (Wii) packs are not rewritten; the item ring was not reached
in a test.
