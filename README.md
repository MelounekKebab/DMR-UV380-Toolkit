# DMR-UV380-Toolkit

A DMR data toolkit for the **TYT MD-UV380 / MD-UV390** (and the Plus 10W), built on
the OpenGD77 firmware and the TA8BMO edition. It turns the radio into a proper DMR
**data** terminal — receiving and sending LRRP positions and TMS text, auto-detecting
colour code and timeslot, logging everything through power-off — and adds a small
Windows companion app to read those logs, manage keys, and show positions on a map.

No extra hardware. Everything here is software: a firmware you flash, plus an optional
PC app.

> **Encrypted transmit is for your own licensed or service frequencies only.** It is
> not allowed on the amateur bands. You are responsible for using this legally.

## What this fork adds

On top of the OpenGD77 / TA8BMO firmware, this build focuses on DMR data:

- **DMR data receive (LRRP / TMS)** — auto-detects the colour code and timeslot of the
  incoming data, so you don't have to set them by hand. Classifies the message type
  (LRRP position, TMS text, ARS, telemetry, …).
- **DMR data send** — a main-menu item to transmit **TMS** text and **LRRP** positions,
  either to everyone or to a single ID you type in. For LRRP you can pick the live
  **GPS** fix or your own saved position.
- **Promiscuous mode** — a toggle (long-press) that listens to everything on the channel,
  ignoring timeslot / colour code / talkgroup, RT4D-style.
- **DMR scanner** — scans a frequency range, recognises the DMR system type (Tier II /
  Tier III, Cap+, Connect+, Hytera, Encrypted), and accepts decimal points in the
  frequency entry. Tuned to catch short transmissions.
- **Motorola Enhanced Privacy (ARC4) encrypted TX** — up to 5 keys, editable on the radio
  (DMR Privacy menu) **and** in the PC app, assignable per channel.
- **Persistent logs** — the heard log and the DMR data log survive power-off.

See the firmware's own history ([`opengd77/README.md`](opengd77/README.md), the TA8BMO
edition) for the many analogue / APRS / 5-Tone features it already carried.

## The PC companion app — HeardLog

A small Windows app (`tools/heardlog`) that talks to the radio over USB:

- **Heard log** — every DMR station the radio heard, with a best-effort system-type guess;
  sort, filter, export to CSV / TXT.
- **Data (LRRP / TMS)** — the DMR data messages. LRRP shows the sender and position on a
  real **OpenStreetMap** map (scroll to zoom, drag to pan). TMS and other types show the
  text and a **hex + ASCII** dump. The type is recognised automatically.
- **Encryption (keys & channels)** — the five ARC4 keys and which key each channel
  transmits with. Read from the radio, edit, write back.

It finds the radio by itself and connects automatically. No install needed — it builds
with the C# compiler that ships with Windows. See
[`tools/heardlog/README.md`](tools/heardlog/README.md).

## Building the firmware

You need STM32CubeIDE (it brings the ARM toolchain and `make`).

1. Run `./prepare` (or `prepare.bat`) in the `opengd77` folder once. It writes an empty,
   0xFF-filled codec section.
2. Build the `MDUV380_10W_PLUS_FW` (Plus 10W) or `MDUV380_FW` (5W / MD-UV380) configuration
   in STM32CubeIDE, or from a shell with the toolchain on the PATH:

   ```
   cd opengd77/MDUV380_firmware/MDUV380_10W_PLUS_FW
   make -j8 all
   ```

   Note the `all`: a bare `make` there quietly builds nothing.

The result is `OpenMDUV380.bin` in that folder. For the 5W radio do the same in
`MDUV380_FW`.

> Pick the file for **your** radio — the 5W and Plus 10W builds use different power and PA
> settings, and must not be flashed on the other model.

**The AMBE codec is not in this source**, and never will be. As with every OpenGD77 build,
the firmware loader adds it from the official TYT firmware when the radio is flashed.
Without it DMR voice does not work.

## Credits

This stands on the work of others:

- [**OpenGD77**](https://www.opengd77.com) — originally conceived by Kai DG4KLU and
  developed by Roger VK3KYY with Daniel F1RMB, Alex DL4LEX, Colin G4EML and many others.
  None of this would exist without them. Full credits in
  [the original README](opengd77/README.md).
- **TA8BMO** — the special edition this builds on (5-Tone, DTMF, Morse, APRS, RX recorder
  and more), itself based on [jamarju's fork](https://github.com/jamarju/opengd77).

The DMR data toolkit and the HeardLog PC app in this repository were added by
[MelounekKebab](https://github.com/MelounekKebab).

## License

The OpenGD77 license applies to the whole tree, including the additions here: see
[`opengd77/license.txt`](opengd77/license.txt) and the header of every source file.
**Commercial use is not allowed.** If you pass on a binary, pass on the license text
with it.
