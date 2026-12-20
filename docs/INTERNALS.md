# How AV-in works, and what this mod changes

Worked out on a Goggles V2 with firmware 10.00.16.84 in "wm150" mode, from the RTOS logs in
`/blackbox/sdrs_log/rta7_log`, the glasses service binary, and tests on the goggles.

AV-in is run by the RTOS core, not by Linux. An ADV7280 decodes the analog signal and sends it to
the RTOS over MIPI CSI. The RTOS code is encrypted on flash and cannot be read in RAM, its data can.

| Address | What |
|---|---|
| `0x1020f428` | Decoder registers written each time AV-in starts. `{map, register, value}`, 32 bits each |
| `0x10e2af14` | 1 while AV-in is enabled. Cached by the other core, so Linux sees changes late |
| `0xfffc10fb` | 1 while AV-in is running. Shared with the glasses service |

## Why AV-in restarts

`ThreadGNDAvInDetectApp` polls the decoder every 100 ms while `0xfffc10fb` is 1:

- No lock in one poll: force NTSC M (register `0x02` = `0x50`).
- Lock: turn autodetection back on (`0x02` = `0x00`).
- The same standard for 4 polls: if it is not NTSC, switch to 50 Hz mode, and back if it is. That
  restarts all of AV-in and retimes the display, which takes seconds and shows the DJI logo.

A weak NTSC signal can be misread for 400 ms (PAL M was seen in the logs), and that is enough.

Writing 0 to `0xfffc10fb` stops this thread. The video itself keeps running.

## Why that used to break recording

Two things look at the same byte:

1. The glasses service refuses to record while it is 0 ("liveview fps is %d, don't start recording!").
2. The RTOS looks at it when the start (102) or stop (103) command arrives on
   `/dev/dmi_media_control`. 1 is the AV-in recorder, 0 is the digital one, which gets no frames.

## What the mod does

`avin-guard` runs in the background:

- It puts its settings into the decoder table, replacing four entries (11-14) that DJI writes with
  the same values just before. The table must not grow: entry 28 is already other RTOS data, which
  versions up to 1.0.2 overwrote when NTSC and "Disable Blue Screen" were both on.
- It clears `0xfffc10fb` as soon as AV-in is in the right mode.
- It patches the check in the running glasses service (in memory), so that it agrees to record.

`libavin_mods.so` is loaded into the glasses service by wtfos-modloader. It sets the byte to 1 for
30 ms around the two recording commands. It does nothing unless `avin-guard` is running and holds a
lock on `/tmp/avin-mods.lock`.

| | NTSC | PAL | Automatic |
|---|---|---|---|
| Autodetection (`0x07`) | off | PAL and NTSC only | DJI default |
| Standard (`0x02`) | `0x50` | detected | detected |
| Lock delay (`0x51`), with blue screen disabled | about 6 s | default | default |
| Detection stopped | as soon as AV-in runs | 3 s after the switch to 50 Hz, or after 20 s | never |

The lock delay is there because DJI's thread makes one check about 0.5 s after start whatever the
byte says. Seeing no lock, it forces NTSC M, which is what we want.

The "advanced" setting is written at start, but DJI's thread replaces it at that first check.

Nothing is written unless the table and the service look exactly as expected. With an unknown
glasses service (Goggles V1, other firmware) NTSC does not stop detection, so recording still works.
Everything is in RAM and gone after a restart of the goggles.

The log is in `/tmp/avin-mods.log`.

## Short freezes during a breakup

A weak signal makes the decoder take noise for a vertical sync, or miss a real one. Two things follow,
both older than 1.1.0 and the same with and without a recording running:

- A field of the wrong length is dropped, usually with the next one (`mipi ringbuffer N error status`
  in the RTOS log). The last picture stays for 30-50 ms. With no signal at all there are none.
- Sometimes about 10 false frame starts arrive within 6 ms. The RTOS has 8 buffers. In about half of
  these cases it then stands still for 400 ms, apparently until a timeout, and catches up.

The second one is the freeze that can be noticed. Per minute with breakups, from the logs:

| | Breakup time | 8 or more frame starts at once | 400 ms stalls |
|---|---|---|---|
| Decoder default | 56 min | 0.8 | 0.4 |
| `0xF9` = `0x08` | 18 min | 1.5 | 0.7 |

`0xF9` limits how far off a vertical sync may be (UG-637, page 86). It was tried because DJI leaves it at
the widest range, and dropped because it did not help. The flights were not the same, so the table does
not prove that it makes things worse.

The buffers and the timeout are in RTOS code that cannot be changed.

## Latency

These are estimates from the logs and the hardware, not measurements.

- The display already runs at 145 Hz during AV-in, so it adds at most about 7 ms.
- The decoder's deinterlacer works on lines within a field, it does not hold back a frame.
- The largest part is that a whole field has to arrive first: 16.7 ms at 60 Hz, 20 ms at 50 Hz.

No decoder setting was found that shortens this, and the buffering is in RTOS code that cannot be
changed. An NTSC camera saves about 3 ms over a PAL one. Other than that, the camera matters most.
