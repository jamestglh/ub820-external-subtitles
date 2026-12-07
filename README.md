# UB820 Helper

Your own subtitles and extra settings for the **Panasonic DP-UB820** Blu-ray player. Helper runs from a USB stick,
lives in the player's memory and leaves its firmware untouched: unplug the player and it is stock again.

[Download 0.4](https://github.com/troleqmaster816/ub820-external-subtitles/releases/tag/v0.4)
· [What's new in 0.4](https://github.com/troleqmaster816/ub820-external-subtitles/releases/tag/v0.4)
· [Set it up](#set-it-up)
· [Questions](#questions-and-fixes)

<p align="center">
  <img src="docs/images/subtitle-on-film.png" alt="A two-line subtitle drawn by UB820 Helper in the Soft Grey look over a film">
</p>

## What you can do

- **Watch any film with subtitles from your USB stick.** Pick `.srt` files, Blu-ray image subtitles (`.sup`) or
  `.txt` files with subtitles from a list, during the film or before it starts.
- **Make subtitles look the way you like.** Choose one of seven looks or make your own in the Subtitle
  Configurator: font, size, brightness, edge, colour and height.
- **Forget about character sets.** Files from Windows-era rips in Polish, Czech, Russian, Greek, Turkish and many
  more show the right letters. No converting to UTF-8.
- **Get the timing right.** Move subtitles earlier or later in small steps while the film plays. Each disc
  remembers its file and its timing.
- **Change what the player normally won't let you:** Blu-ray and DVD region, PAL DVDs on North American players,
  skipping through warnings and trailers, the Netflix button and auto power-off.

| | |
| --- | --- |
| <img src="docs/images/external-subtitles.png" width="480" alt="External Subtitles list in the Folders view, the loaded file marked with a dot"> | <img src="docs/images/subtitle-configurator.png" width="480" alt="Subtitle Configurator with the Looks tab open and Cinema Box shown over a film"> |
| Pick a file in **External Subtitles** | Choose a look in the **Subtitle Configurator** |

## What you need

| | |
| --- | --- |
| **Player** | Panasonic DP-UB820 or DP-UB824. The DP-UB420, DP-UB424 and DP-UB9000 are not supported. |
| **Firmware** | 1.82 or 1.85. Firmware 1.84 is not supported: update the player to 1.85 first. |
| **USB stick** | Formatted as **FAT32**, in the **front** USB port. Use one Helper stick at a time. |

Helper is tested on firmware 1.82; 1.85 should work too. Reports from 1.85 owners are welcome.

Newer revision "A" players have not been tried yet.

## Set it up

1. Extract the release ZIP to the root of the USB stick, so that `LOADER.MKV` sits next to the `sub` folder.
2. Copy your subtitle files anywhere on the stick. Folders are fine.
3. Start from a fresh power-up. If Quick Start is on, unplug the player for a few seconds first.
4. Put the stick in the front USB port, open **USB > Video** and play `LOADER.MKV`. The player says the file
   cannot be played: that is expected. Close the message.
5. Play a disc and press **INTERNET** on the remote. The subtitle list opens.

Helper stays active until the player fully restarts (with Quick Start on, that can be days). Leave the stick in the
player while Helper runs: your subtitle files and your choices live on it.

To go back to the stock player, unplug it for a few seconds and start it without playing `LOADER.MKV`.

### Updating from 0.3 or 0.3.1

1. Copy `sub/engage` and the `sub/helper-fonts` folder from the new ZIP to your stick, replacing the old
   `sub/engage`. `LOADER.MKV` is the same as in 0.3: leave it as it is.
2. Keep your other files in `sub/`: your saved choices, the subtitle memory of your discs and any SSH files stay
   as they are.
3. Unplug the player for a few seconds, start it and play `LOADER.MKV` as usual.

If you kept your own `sub/modules.cfg` from 0.3, the **CPU optimization** row stays hidden. To see it, take the new
`modules.cfg`, or set `enabled=1` under `[cpu]` in yours.

The INTERNET button now opens your subtitles instead of the internet portal. To get the portal back, set
`internet_key=internet` under `[remote]` in `sub/modules.cfg`.

## Open UB820 Helper

- Press the **Netflix button** anywhere: on the home screen, in a menu or during a film. Press it again to close.
- Or press **OPTION** and choose the **UB820 Helper** tile.
- Or open **Setup > Player Settings > System > UB820 Helper**.

During playback, the **INTERNET** button opens the subtitle list. RETURN goes back one step.

## Pick a subtitle file

Press **INTERNET**, or press **OPTION** and choose **External Subtitles**. Highlight a file and press **OK**. The
subtitles start at the current point of the film, and a line under the list confirms the file is loaded. The file
in use is marked with a dot.

<p align="center">
  <img src="docs/images/external-subtitles-all.png" width="640" alt="External Subtitles in the All subtitles view, every subtitle file of the stick in one list">
</p>

The list shows `.srt` files, Blu-ray image subtitles (`.sup`, sometimes called PGS) and `.txt` files that contain
subtitles. Other `.txt` files stay hidden. A folder shows up to 64 entries.

| Button | What it does |
| --- | --- |
| RED | Turns subtitles on or off. The disc's own subtitles are not affected. |
| GREEN | Text brightness. ◀▶ change it by 1 %, ▲▼ by 10 %, OK keeps it, RETURN cancels. The film keeps playing. |
| YELLOW | Switches between **Folders** and **All subtitles**, every subtitle file of the stick in one list. |
| BLUE | Lists folders first or files first. |

Playback buttons keep working while the list is open: pause, skip, fast forward and stop go straight to the film.

**Each disc remembers its file.** The next time you play a Blu-ray, its subtitles come back on their own, with
the timing and character set you chose (up to 200 discs). A disc you have never set up opens `sub/sub.srt` if
that file exists. If a remembered file was moved or deleted, Helper tells you so and shows no subtitles, so you
never get another film's subtitles by mistake.

**Timing and letters** live in the player's own **Subtitle Settings** page (OPTION menu), next to **Subtitle
Configurator**:

- **Synchronization** opens a small window. Move the subtitles up to 5 minutes earlier or later, in steps of
  0.05 s (◀▶) or 1 s (▲▼). RED **Last line now** and BLUE **Next line now** line up a subtitle with the words you have
  heard; YELLOW **As in file** goes back to the file's own timing. OK saves it for this disc.
- **Character Code** sets how the file's letters are read. Helper recognises the character set (sometimes called
  encoding) of most files on its own. When it is not sure, it asks once: **Which line looks right?** Pick the line
  that reads correctly and press OK. The answer is kept for that file.

| | |
| --- | --- |
| <img src="docs/images/synchronization.png" width="480" alt="Synchronization window at the top of the screen, subtitles 1.25 s earlier"> | <img src="docs/images/which-line-looks-right.png" width="480" alt="Which line looks right? question with two readings of the same French line"> |
| **Synchronization** during a film | **Which line looks right?** |

<details>
<summary>Character sets Helper reads</summary>

Unicode (UTF-8, UTF-16 and UTF-32), Central European (Windows-1250 and ISO-8859-2), Western (Windows-1252 and
ISO-8859-15), Cyrillic (Windows-1251, ISO-8859-5 and KOI8-R), Greek (Windows-1253 and ISO-8859-7), Turkish
(Windows-1254 and ISO-8859-9), Baltic (Windows-1257 and ISO-8859-13), Hebrew (Windows-1255), Arabic (Windows-1256)
and Simplified Chinese (GB2312).

</details>

## Make subtitles look your way

Open the **Subtitle Configurator** from the top row of the UB820 Helper page, or from **Subtitle Settings** during
a film. A panel opens at the top of the screen and the subtitle below it changes as you move between looks, so you
see the result on your own film before you keep it.

<p align="center">
  <img src="docs/images/subtitle-configurator.png" width="720" alt="Subtitle Configurator: Looks tab with eight tiles, Cinema Box focused, its subtitle shown over the film below the panel">
</p>

- **Looks:** Classic (the player's own subtitles, exactly), Soft Grey, Clean, Bold Edge, Cinema Box, Yellow,
  Large & Clear, and **Your style**. Press OK on a look to use it.
- **Adjust:** Font, Size, Brightness, Edge, Colour and Height. Changing the font, size, edge, colour or height
  makes Your style.
- **Details:** finer control of the text, outline, shadow, box and layout.
- **Applies to:** one style for all screens, or separate ones for SDR, HDR and Dolby Vision.
- **Fonts:** the player's own fonts, or one of three that come with Helper: Noto Sans, Liberation Sans and
  Atkinson Hyperlegible.

| | |
| --- | --- |
| <img src="docs/images/look-classic.png" width="480" alt="The Classic look: the player's own white subtitles with a black edge"> | <img src="docs/images/look-soft-grey.png" width="480" alt="The Soft Grey look: warm grey text with a soft edge"> |
| Classic | Soft Grey |
| <img src="docs/images/look-cinema-box.png" width="480" alt="The Cinema Box look: white text on a dark box"> | <img src="docs/images/look-large-clear.png" width="480" alt="The Large and Clear look: large bold text on a dark box"> |
| Cinema Box | Large & Clear |

Your choice is saved on the stick and used for every film. Blu-ray image subtitles (`.sup`) keep their own look:
they are pictures, so the Configurator says so while one is playing.

## Player options

The **UB820 Helper** page and its copy in **Setup > Player Settings > System > UB820 Helper** hold Helper's
settings. Every choice is saved on the USB stick and comes back the next time you start Helper.

<p align="center">
  <img src="docs/images/helper-page.png" width="640" alt="UB820 Helper page in the OPTION menu with its rows and their values">
</p>

| Row | What it does | Default |
| --- | --- | --- |
| **Subtitle Configurator** | Opens the Subtitle Configurator. Shows the look in use. | Classic |
| **Blu-ray region** | Plays Blu-rays from other regions: **A**, **B**, **C** or all three. Takes effect with the next disc. | Player default |
| **DVD region** | Plays DVDs from other regions: no region check, **Auto**, or a region from 1 to 8. The drive may still refuse some encrypted DVDs from another region. | Player default |
| **PAL DVD** | Only on North American players, which cannot play PAL DVDs: turn it On to play them. Takes effect with the next disc. Not yet tested on a North American player; [let me know](https://github.com/troleqmaster816/ub820-external-subtitles/issues) how it works. | Off |
| **Unlock disc controls** | Lets you skip, fast forward, jump to a chapter, open the menu and change audio or subtitles where a disc normally blocks it, such as during warnings and trailers. Takes effect with the next disc. Discs that ignore the remote in their own menus stay as they are. Not yet tested on every player; [let me know](https://github.com/troleqmaster816/ub820-external-subtitles/issues) if something looks wrong. | Off |
| **Netflix button** | Opens UB820 Helper, opens Netflix as usual, or does nothing. | UB820 Helper |
| **Auto power-off** | Keeps or turns off the player's automatic shutdown when idle. Switching the player off by hand always works. | On |
| **CPU optimization** | Lets two of the player's background tasks rest until they have work, so the player runs cooler. Not yet tested on every player; [let me know](https://github.com/troleqmaster816/ub820-external-subtitles/issues) if something looks wrong. | Off |
| **Helper log** / **Save log to USB** | Shows Helper's recent messages, or saves them to the stick. | |

Helper tells you whether a change is saved. With no stick in the port, a change is applied until the next restart
and the page says so.

| | |
| --- | --- |
| <img src="docs/images/setup-tile.png" width="480" alt="UB820 Helper in Setup, Player Settings, System, with the same rows"> | <img src="docs/images/helper-page-pal-dvd.png" width="480" alt="UB820 Helper page on a North American player, with the PAL DVD row under DVD region"> |
| The same rows in **Setup** | **PAL DVD** on a North American player |

## Questions and fixes

**Helper does not start.** Start from a fresh power-up: unplug the player for a few seconds, then play
`LOADER.MKV` from **USB > Video**. Check that the stick is FAT32, in the front port, and that `LOADER.MKV` is next
to the `sub` folder.

**My file is not in the list.** Helper lists `.srt`, `.sup` and `.txt` files with subtitles, up to 64 entries per
folder.
MicroDVD, ASS/SSA and VobSub (`.sub` with `.idx`) files are not read: convert them to `.srt`. Press YELLOW to see
every subtitle file of the stick in one list.

**The letters are wrong.** Open **Subtitle Settings > Character Code** and pick the right character set for this
file. Helper remembers it.

**Subtitles come too early or too late.** Open **Subtitle Settings > Synchronization** and move them; OK saves it
for this disc.

**"Some characters cannot be shown".** The file contains letters none of the fonts can draw. Try another font in
the Subtitle Configurator, or check the file's character set. Hebrew and Arabic are shown left to right.

**"Remembered subtitle file could not be opened".** The file this disc remembered was moved, renamed or deleted.
Pick it again from the list.

**A change says "Applied for now".** Helper could not save it to the stick, usually because the stick was taken
out. The change works until the next restart; choose it again with the stick in place to keep it.

**The list says "USB busy".** Helper was writing to the stick at that moment. Choose the file again.

**A very large file takes a moment.** Files up to 4 MB are read; the biggest take two or three seconds to appear.

**Something froze.** Unplug the player for a few seconds and start it without `LOADER.MKV`: it is stock again. If
you can, start Helper once more, choose **Save log to USB** and attach `sub/ub820_submenu.log` to a
[new issue](https://github.com/troleqmaster816/ub820-external-subtitles/issues).

## Advanced

<details>
<summary>Settings file: <code>sub/modules.cfg</code></summary>

[`sub/modules.cfg`](USB-CONTENTS/sub/modules.cfg) sets what Helper starts with. Each section is one part of Helper,
and its comments explain every line. Restart the player after editing it. Choices made in Helper's menus are saved
in `sub/ub820_menu.cfg` and win over `modules.cfg`; delete that file to go back to the `modules.cfg` values.

</details>

<details>
<summary>What Helper keeps on the stick</summary>

| File | What it is |
| --- | --- |
| `LOADER.MKV` | starts Helper |
| `sub/engage` | Helper itself |
| `sub/modules.cfg` | the settings file |
| `sub/helper-fonts/` | the three fonts that come with Helper, with their licences |
| `sub/sub.srt` | subtitles for discs you have not set up yet (optional) |
| `sub/ub820_menu.cfg` | choices made in Helper's menus |
| `sub/ub820_subtitles.cfg` | the file and timing each disc remembers |
| `sub/ub820_encodings.cfg` | the character set chosen for each file |
| `sub/ub820_submenu.log`, `sub/ub820_submenu.prev.log` | logs, when saved |

</details>

<details>
<summary>Logs</summary>

Choose **Save log to USB** on the UB820 Helper page whenever you need a log. To save it all the time, set
`save=always` under `[log]` in `modules.cfg`. The previous session's log is kept as `sub/ub820_submenu.prev.log`.
Set `diagnostics=1` to also record crashes and the player's own messages.

</details>

<details>
<summary>SSH</summary>

Set `enabled=1` under `[ssh]` in `modules.cfg`, put your public key in `sub/authorized_keys`, restart the player
and start Helper. Choose **Start SSH** on the UB820 Helper page to see the player's address:

```sh
ssh -p 2222 root@PLAYER_IP
```

SSH runs in memory and is gone after a full restart. The player keeps the same host key on the stick, so your SSH
client does not warn after a restart. Only turn SSH on in a network you trust. More in
[source/tools/ssh/README.md](source/tools/ssh/README.md).

</details>

## Source and licence

See [CONTRIBUTING.md](CONTRIBUTING.md) for building Helper from source.

UB820 Helper is [MIT-licensed](LICENSE). Bundled components keep their own licences:
[SSH tools and BusyBox](source/tools/ssh/README.md), [CPU kernel component](source/features/cpu/kernel/README.md),
[GNU C Library](source/licenses/README.md), and the fonts Noto Sans, Liberation Sans and Atkinson Hyperlegible
under the SIL Open Font License (`sub/helper-fonts/`).

This is an unofficial project and is not affiliated with Panasonic.
