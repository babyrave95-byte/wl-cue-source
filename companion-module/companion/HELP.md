## Widelane WL Cue

Controls WL Cue and shows on the buttons what it is doing. Needs **WL Cue 0.2.0** or later and **Companion 4.0** or later.

### Set up

1. In WL Cue, open **Window, Settings** and look under **Bitfocus Companion**.
2. If Companion runs on another computer, choose **The whole network**. From the start only the same computer is allowed. If the Windows firewall asks, allow it.
3. In Companion, enter the address and port that WL Cue shows. `127.0.0.1` means the same computer, and the port is 4873 unless you have changed it.

The connection has no password. Use **The whole network** only on a network you trust.

### Ready-made buttons

Open **Buttons, Presets, WL Cue** and drag what you need to the grid: GO, standby, stop, pause, time left, master level, outputs, and one button for each cue in the open show.

- Cue buttons follow the **cue number**. If you renumber the cues, a button starts the cue that now has its number. If two cues have the same number, the first one is used.
- A cue button is green while the cue plays, amber when it is paused, and shows progress and time left. Its text is amber when the cue is standing by.
- Time left follows the latest started cue that has an end. A loop without end shows _No end_.
- Buttons marked _Dial_ also work on a Stream Deck +.

### Good to know

- **GO** works as in WL Cue. A second GO within the time under _GO protection_ in WL Cue is ignored.
- **Stop all: fade out** works as Esc. Press again during the fade to stop at once.
- If WL Cue is busy, for example with an open file window, presses older than 1.5 seconds are skipped. Stop is always carried out.
- **Show: save** works when the show has been saved once in WL Cue. Opening shows is done in WL Cue.
