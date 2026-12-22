# Passband

**A satellite ground station in your terminal.** Tune your SDR, watch the waterfall, listen to what is on the air, and decode satellites live, all without leaving the command line.

![Live decoding of the AO-73 satellite in Passband](docs/satellite.gif)

Passband runs the real engine of [SatDump](https://github.com/SatDump/SatDump) and gives it a new home: a fast, colourful terminal interface with every radio, decoder, graph and tool in reach.

> Passband is an independent project built on SatDump. It is not an official SatDump release.

## What you can do

- **See the band**: spectrum, waterfall and constellation, drawn as real pixels in Ghostty and Kitty.
- **Decode live**: more than 180 signal types from SatDump, including Meteor, NOAA, MetOp, GOES, Elektro-L and FengYun.
- **Watch a picture arrive**: while a Meteor LRPT signal decodes, its image is drawn line by line beside the spectrum.
- **Read FUNcube telemetry**: a decoder made for Passband, for AO-73, EO-88, JO-97 and UKube-1.
- **Listen**: NFM, WFM, AM, DSB, USB, LSB and CW, while everything else keeps running.
- **Track planes**: aircraft around you on a real map, with a list and every message as it is decoded.
- **Know what flies over**: the next passes of weather and amateur satellites, where to point, and what to tune to.
- **Record, track and process**: baseband recording, pass tracking, rotator control, composites, overlays and map projections.

![Listening to NFM, AM and CW signals](docs/listen.gif)

## Get started

| System | How | Tested |
|---|---|---|
| Ubuntu 24.04 | Ready-made SatDump package, then build Passband | Yes |
| Fedora 44 | Build SatDump, then build Passband | Passband yes, SatDump commands come from its guide |
| Windows 11 | Ubuntu 24.04 inside WSL 2 | Not yet |
| macOS | Ubuntu 24.04 in a virtual machine | Not yet |

Passband is a Linux program and needs **SatDump 1.2.2**. Other versions will not work. If you try it on Windows or macOS, please open an issue and say how it went!

### Linux

#### Ubuntu 24.04

1. Install the tools and libraries:

   ```bash
   sudo apt update
   sudo apt install wget git g++ cmake ninja-build pkgconf libpulse-dev libvolk-dev \
     libfftw3-dev libpng-dev zlib1g-dev libnng-dev libzstd-dev ocl-icd-opencl-dev \
     libcurl4-openssl-dev
   ```

2. Install SatDump 1.2.2:

   ```bash
   wget https://github.com/SatDump/SatDump/releases/download/1.2.2/satdump_1.2.2_ubuntu_24.04_amd64.deb
   sudo apt install ./satdump_1.2.2_ubuntu_24.04_amd64.deb
   ```

3. Build and install Passband:

   ```bash
   git clone https://github.com/pahasara2003/passband.git
   cd passband
   cmake -S . -B build -G Ninja
   cmake --build build
   sudo cmake --install build
   ```

4. Start it:

   ```bash
   passband
   ```

#### Fedora

1. Install the tools and libraries:

   ```bash
   sudo dnf install git cmake ninja-build g++ fftw-devel volk-devel libpng-devel zlib-devel \
     jemalloc-devel hdf5-devel libtiff-devel nng-devel curl-devel glfw-devel zenity \
     portaudio-devel libzstd-devel rtl-sdr-devel hackrf-devel airspyone_host-devel \
     libomp-devel ocl-icd-devel pulseaudio-libs-devel
   ```

2. Build SatDump 1.2.2. This one takes a while, so put the kettle on:

   ```bash
   git clone --branch 1.2.2 --depth 1 https://github.com/SatDump/SatDump.git
   cmake -S SatDump -B SatDump/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
   cmake --build SatDump/build
   sudo cmake --install SatDump/build
   ```

3. Follow steps 3 and 4 of the Ubuntu instructions.

#### Other distributions

Build SatDump 1.2.2 with the [instructions for your distribution](https://github.com/SatDump/SatDump/tree/1.2.2#linux), add the PulseAudio client library and Ninja, then follow steps 3 and 4 above. If SatDump is not in `/usr` or `/usr/local`, add `-DSATDUMP_PREFIX=/your/folder` to the first `cmake` command.

### Windows

Passband runs inside WSL 2, the Linux system built into Windows 11.

1. Open PowerShell as administrator, install Ubuntu, and restart if asked:

   ```powershell
   wsl --install -d Ubuntu-24.04
   ```

2. Open **Ubuntu 24.04** from the Start menu and follow the [Ubuntu steps](#ubuntu-2404).

3. For sharp graphs, install Kitty in Ubuntu and start Passband from its window. Windows Terminal works too, with coloured blocks instead of pixels.

   ```bash
   sudo apt install kitty
   kitty passband
   ```

4. To use a USB radio, install [usbipd-win](https://github.com/dorssel/usbipd-win) in PowerShell:

   ```powershell
   winget install --interactive --exact dorssel.usbipd-win
   ```

   Find your radio in the list, then share it, using its own bus ID in place of `4-4`. `bind` needs an administrator window and is only needed once. Repeat `attach` each time you plug the radio in.

   ```powershell
   usbipd list
   usbipd bind --busid 4-4
   usbipd attach --wsl --busid 4-4
   ```

### macOS

Passband runs in a Linux virtual machine.

1. Install [UTM](https://mac.getutm.app) and create an Ubuntu 24.04 **desktop** machine. Choose the QEMU engine, not Apple Virtualization, so that USB devices can be shared.

2. In Ubuntu, follow the [Ubuntu steps](#ubuntu-2404). On a Mac with Apple silicon, use this SatDump package in step 2:

   ```bash
   wget https://github.com/SatDump/SatDump/releases/download/1.2.2/satdump_1.2.2_arm64.deb
   sudo apt install ./satdump_1.2.2_arm64.deb
   ```

3. Install Kitty in Ubuntu for sharp graphs: `sudo apt install kitty`, then `kitty passband`.

4. To use a USB radio, plug it in and choose it from the USB menu of the UTM window.

**If USB sharing gives you trouble** on Windows or macOS, run `rtl_tcp` on the computer that holds an RTL-SDR and choose the RTL-TCP source in Passband.

## Your first signal

1. Plug in your radio and start `passband`.
2. On the **Receive** page, open the source list and choose your radio. No radio yet? Choose **File Source** and open a recording.
3. Set the frequency: click a digit, then press or hold up or down, scroll, or type. `Enter` lets you type it in MHz.
4. Press **Start radio**. The spectrum and waterfall come alive.
5. If the picture is too dark or too bright, change **min** and **max** on the edge of the spectrum, or press **Fit levels to the signal** in the View tab.

### Listen to something

Open the **Listen** tab, choose a mode and press **Listen**. Then click or drag on the spectrum or waterfall to choose what you hear. FM broadcast stations (WFM) are a great first test. Bandwidth, squelch and volume are in the same tab. WFM plays in mono. If Passband says the radio's gain is 0, press **Use automatic gain**.

### Decode a satellite live

1. Open the **Decode** tab and search for your satellite.
2. Select it, and choose a frequency preset if it has one.
3. Start the radio, then press **Decode live** as the satellite rises.

For **FUNcube** satellites, search for `ao-73`. Tune within about 4 kHz, and the Doppler shift is followed for you. A frame arrives every five seconds:

![Telemetry from AO-73](docs/telemetry.png)

Values are saved as text along with the raw frames. For JO-97 and UKube-1, Passband saves messages and raw frames but does not translate the values.

### Decode a recording

On the **Decode** page, work from left to right: choose the signal, the recording and a folder for the results, then start.

![The Decode page](docs/decode.png)

You can also do it in one line, as with SatDump:

```bash
passband PIPELINE LEVEL INPUT OUTPUT [--options]
```

### Look at the pictures

Decoded images open on the **Images** page, with SatDump's channels, composites, enhancements, overlays and map projections. Scroll to zoom and drag to move.

### Track planes

Aircraft announce their position, height and speed on 1090 MHz, and an RTL-SDR can hear them from far away.

1. Open the **Planes** page, press **Station** and enter where you are.
2. Put the antenna by a window or outside. A straight wire about 6.9 cm long already works.
3. Press **Track planes**. Passband tunes the radio, and gives it back as it was when you stop.

![Simulated planes on the Planes page](docs/planes.png)

Colours show the height. Click a plane on the map or in the list for its details and trail, and press **Follow on the map** to stay with it. The radio needs to receive at least 2.4 MHz at once.

Plane tracking is new and has so far been tested with simulated signals only. If you try it with a real radio, please open an issue and say how it went!

The street map is loaded from [openstreetmap.org](https://www.openstreetmap.org), which therefore sees the area you look at. Press **Offline map** for a simpler map that needs no internet.

### See what flies over

The **SatTrack** page lists the coming passes of Meteor-M2 3 and 4, the ISS, SO-50 and AO-73. Choose one to see its path over the ground and across your sky, the expected signal, and the frequency corrected for Doppler shift. **Tune the radio** sets the radio to it.

![The SatTrack page](docs/sattrack.png)

Press **Station** to set your position and antenna gain, and **Update orbits** every few days. Drag the title of a panel onto another to swap them.

### Follow a satellite automatically

Open the **Track** tab on the Receive page, update the orbits and choose a satellite. Rotator control and automatic recording are there too.

## Keys

| Key | What it does |
|---|---|
| `F1` | Show all keys |
| `F2` | Show or hide the live image |
| `F3` | Show or hide the log |
| `Alt+1` to `Alt+9` | Switch the page |
| `Tab`, arrows, `Enter` | Move around and press things |
| `Shift+X` and arrows | Move FFT max (up, down) or min (left, right) |
| Double-click on the spectrum | Tune there |
| `Ctrl+Q` | Quit |

## Terminals

Ghostty and Kitty show graphs and pictures as real pixels. Other terminals show coloured blocks. A large window gives the best layout.

- `PASSBAND_GRAPHICS=blocks passband` always uses blocks. This is handy over a slow SSH connection, since pictures can need about 3 MB per second.
- `PASSBAND_FX=off passband` turns off page transitions.

## Where things are saved

- **Recordings and live decodes**: the folder you started Passband from, unless you choose others under Settings.
- **Settings**: `~/.config/satdump`, shared with SatDump.
- **Map tiles**: `~/.config/satdump/osm_tiles`. You can clear them under Settings.
- **Log**: `~/.cache/passband/passband.log`

## If something goes wrong

- **The radio is not in the list**: close other SDR programs, unplug the radio and plug it in again, then press the refresh button beside the list.
- **An RTL-SDR will not start**: Linux may be using it as a TV receiver. Run `sudo modprobe -r dvb_usb_rtl28xxu`, then try again.
- **`cmake` cannot find `SD_INCLUDE` or `SD_CORE`**: SatDump 1.2.2 is not installed, or is in another folder. Use `-DSATDUMP_PREFIX`.
- **Only static**: raise the gain in the Radio tab and check the antenna. Filters and amplifiers made for satellites block FM broadcast stations.
- **No planes**: move the antenna higher or to a window. If the list fills but the map stays empty, check your station's position.
- **No sound**: check that PulseAudio or PipeWire is running, and that Mute is off and Squelch is at its lowest in the Listen tab.
- **It crashed**: please open an issue with the last lines of the log. Remove your station's position first if it appears there.

## For developers

```bash
cmake --build build --target funcube_test listen_test adsb_test
ctest --test-dir build
```

The tests check the FUNcube decoder, every listening mode and the plane decoder with generated signals. `build/adsb_test planes.s8 51.47 -0.45 60` also writes a recording of simulated planes around a place (8-bit, 2.4 MHz) for the File Source. The clips above use a public AO-73 recording from [satellite-recordings](https://github.com/daniestevez/satellite-recordings), mixed with generated NFM, AM and CW stations.

| Folder | What is in it |
|---|---|
| `src/` | Passband: interface, terminal drawing, listening, FUNcube and plane decoders, maps |
| `meteor/`, `satdump-ui/` | Files copied from SatDump |
| `tests/` | Tests |

## Thank you

Passband exists because of [SatDump](https://github.com/SatDump/SatDump) and everyone who contributes to it. The FUNcube decoder follows the format documented by [gr-satellites](https://github.com/daniestevez/gr-satellites), and the plane decoder follows [The 1090 Megahertz Riddle](https://mode-s.org/1090mhz/). Street maps are © [OpenStreetMap](https://www.openstreetmap.org/copyright) contributors.

## License

Copyright (C) 2026 pahasara2003

Passband is free software under the [GNU General Public License, version 3](LICENSE), the same license as SatDump. You may use, change and share it. If you share a changed version, share its source code under the same license.
