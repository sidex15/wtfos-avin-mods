# wtfos - Av in mods
Lets you select the encoding type and enable static when signal is lost from the fpv-wtf configurator!

It also keeps a weak analog signal from restarting AV-in (black screen, blue screen, DJI logo), and
recording keeps working while it does.

## Settings
Restart the goggles after changing these.

| Setting | Use it when |
|---|---|
| Encoding: NTSC | Your camera sends NTSC (60Hz). Check this in the camera or OSD settings |
| Encoding: PAL | Your camera sends PAL (50Hz). Turn the camera on first, the goggles need to see it to switch to 50Hz |
| Encoding: AUTOMATIC | You want DJI's own behaviour |
| Disable Blue Screen | You want static instead of a blue screen. Recommended |

Pick the one your camera really uses. Before 1.1.0 "PAL" was also the way to stop the black screens with
an NTSC camera; use NTSC for that now.

Recording while AV-in is protected needs the Goggles V2. On other goggles or firmware versions NTSC
leaves DJI's detection on, so that recording keeps working.

## Building
`make NDK=/path/to/android-ndk` puts the package in `ipk/`. See [docs/INTERNALS.md](docs/INTERNALS.md)
for how it works.
