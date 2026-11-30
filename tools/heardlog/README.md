# DMR Heard Log & Keys — PC companion app

A small Windows app for the TA8BMO firmware (TYT MD-UV380 / MD-UV390). It talks to the radio over USB and shows
what the radio heard, lets you manage the encryption keys, and reads the DMR data log.

![window](../../docs/screenshots/heardlog.png)

## What it does

- **Heard log** — every DMR station the radio heard: frequency, talkgroup/PC, source ID, colour code, timeslot, how
  often, strongest RSSI, and a best-effort **System** guess (Tier II/III, Cap+, Connect+, Hytera, encrypted). Sort by
  any column, filter, save to **CSV** or **TXT**, or clear the log in the radio.
- **Data (LRRP / TMS)** — the DMR data messages. LRRP shows the sender and position on a real **OpenStreetMap** map
  (scroll to zoom, drag to pan, double-click to reset). TMS and other types show the text and a **hex + ASCII** dump.
- **Encryption (keys & channels)** — the radio's five ARC4 (Motorola Enhanced Privacy) keys and which key each channel
  transmits with. Read from the radio, edit, write back.

The app finds the radio by itself (it looks for the OpenGD77 USB device, then probes USB serial ports) and connects
automatically. Only one program can hold the COM port at a time, so close the CPS before connecting, and disconnect
here before using the CPS.

## Build

No install needed — it uses the C# compiler that ships with Windows (.NET Framework 4.x).

```
build.bat
```

That produces `HeardLog.exe`. It runs on any Windows 10 / 11 as-is.

Source files: `HeardLogApp.cs` (main window + protocol), `DataPanel.cs` (data tab), `OsmMap.cs` (the map),
`CryptoPanel.cs` (keys tab). `HeardLogApp.py` is an earlier Python version kept as a reference.

## USB protocol

The app uses the firmware's CPS read/write command (`R` / `X`) with a few TA8BMO areas:

| Area | Meaning |
|------|---------|
| 0x50 / 0x51 | heard log: read / clear |
| 0x52 / 0x53 / 0x54 | key table: read-write / save / channel list |
| 0x55 | data message log |

Everything the radio keeps for this app lives in the external flash or RAM; nothing in the normal codeplug is touched.

## Note

Encrypted transmit is for your own licensed or service frequencies only — it is not allowed on amateur bands.
