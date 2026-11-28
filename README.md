# RetroWave OPL3 Express for foobar2000

A standalone Windows foobar2000 component for playing OPL music through the Yamaha YMF262 on SudoMaker's RetroWave OPL3 Express. The component writes register updates over USB serial. The board produces the sound at its analog output.

## Features

- **Dedicated playback thread.** A monotonic clock schedules serial register writes outside the foobar2000 UI thread to keep note timing steady while you use the interface. If writes fall far behind, the player restores the chip state for the current playback position.
- **Reconnect and resume.** Unplug and reconnect the RetroWave mid-track just like a pair of headphones. The player pauses and releases the serial port when you unplug it. Leave the reconnect dialog open and the player will restore the OPL3 registers and pick up where you left off when you plug it back in.
- **Decoder fallback.** If the board is unavailable when a track starts, foobar2000 automatically tries another enabled decoder. You can also switch to another decoder from the reconnect dialog.
- **Pop-free hardware seeking.** The player releases old notes and restores the registers for the target position while the chip is muted. The configurable seek fade-in has three settings, **Off**, **50 ms** (the default), and **100 ms**.
- **Live OPL3 monitor.** View both register banks, see which of the 18 channels have their keys on, and inspect decoded operator settings, chip controls, and the active serial configuration.

## Use

1. Install `foo_retrowave.fb2k-component` from **Preferences → Components**.
2. Open **Preferences → Playback → Decoding → RetroWave OPL3 Express**. Select the board's COM port and apply the settings. Use **Refresh** after connecting the board.
3. Open a music file or an archive containing supported music. foobar2000's archive reader opens ZIP members.
4. Listen through the board's analog output and adjust its physical volume knob. The foobar2000 play, pause, seek, stop, and mute controls operate the hardware playback.

Preferences follow the foobar2000 theme and show the selected port's device name, USB ID, and USB revision when Windows supplies them. The saved selection is marked **unavailable** when Windows stops listing it. The serial protocol sends register writes without a playback acknowledgement, so a port that accepts writes can still be connected to different hardware.

Keep the reconnect dialog open while you reconnect the board or free the COM port. The dialog and foobar2000 console show the failed operation and the Windows error code and description when available. Startup serial failures are logged to the console.

Close the dialog or choose **Try another decoder** to hand the track back to foobar2000. To use a fallback, enable another decoder for that file under **Preferences → Playback → Decoding** and put it below RetroWave. A seekable fallback decoder resumes at the paused position. If no other decoder can open the track, playback stops.

Under **RetroWave OPL3 Express → File Types**, uncheck any extensions you want another decoder to handle and click **Apply**. All extensions are enabled by default. The setting takes effect the next time a file is opened.

Adjust **Seek fade** on the main RetroWave page. If you seek while paused, the fade begins when you resume playback.

The first use of a port and normal foobar2000 shutdown can reset the board. Seeks, track changes, and ordinary stops use register writes to clear notes, and stopping releases the port. Windows also closes the port if foobar2000 terminates abruptly. Use **Reset board** on the main preferences page to reset the selected port on demand. The button stops any active RetroWave playback first.

foobar2000 receives silent PCM for its playback controls. The component reads metadata and validates file contents without a board. Converter and ReplayGain scanning require a software decoder that produces PCM audio.

Open **View → RetroWave OPL3 Monitor** during playback to inspect the latest values sent through the serial port. **Register Matrix** shows both banks in hexadecimal and highlights recent changes. A `--` marks an address with no captured value. In **Commands**, select one of the 18 channels to see its current pitch, key, output routing, and operator settings. Choose **Chip controls** to see OPL3 mode, four-operator pairing, timers, and percussion settings.

## Screenshots

### Preferences

<p>
  <a href="docs/screenshots/main-window.png"><img src="docs/screenshots/main-window.png" width="48%" alt="RetroWave preferences showing the COM port, device details, seek fade, and board reset"></a>
  <a href="docs/screenshots/file-preferences.png"><img src="docs/screenshots/file-preferences.png" width="48%" alt="File Types preferences for enabling individual extensions"></a>
</p>

### OPL3 monitor

<p>
  <a href="docs/screenshots/registers.png"><img src="docs/screenshots/registers.png" width="48%" alt="Register Matrix showing both OPL3 banks and highlighting recent writes"></a>
  <a href="docs/screenshots/commands.png"><img src="docs/screenshots/commands.png" width="48%" alt="Channel State showing active keys and decoded register values for the selected channel"></a>
</p>

<p>
  <a href="docs/screenshots/chip-controls.png"><img src="docs/screenshots/chip-controls.png" width="48%" alt="Chip Controls showing OPL3 mode, four-operator pairing, percussion, and timers"></a>
</p>

## Formats

| Formats | Extensions |
| --- | --- |
| VGM, DOSBox Raw OPL 0.1 and 2.0, Rdos AdLib Capture, OPL Binary v1, and single-device OPL S98 v3 | `.vgm`, `.vgz`, `.dro`, `.raw`, `.rac`, `.opb`, `.s98` |
| Apogee and Wolfenstein register logs at 560 Hz for IMF and 700 Hz for WLF and ADLIB | `.imf`, `.wlf`, `.adlib` |
| Creative Music File, SoundFX Macs Opera, and FM-only Scream Tracker 3 | `.cmf`, `.s3m` |
| AdLib, Sound Blaster FM, and game music formats | `.a2m`, `.adl`, `.agd`, `.amd`, `.bam`, `.bmf`, `.cff`, `.d00`, `.dfm`, `.dmo`, `.dtm`, `.got`, `.ha2`, `.hsc`, `.hsp`, `.hsq`, `.ksm`, `.ld0`, `.lds`, `.m`, `.mad`, `.mkf`, `.mkj`, `.msc`, `.mtk`, `.mtr`, `.pis`, `.plx`, `.rad`, `.rix`, `.rol`, `.sa2`, `.sat`, `.sdb`, `.sng`, `.sop`, `.sqx`, `.xad`, `.xms`, `.xsm` |

The AdPlug readers play the default song in multi-song files. `.a2m` covers versions 1, 4, 5, and 8, `.adl` covers Coktel Vision and Westwood, and `.rad` covers versions 1.0 and 2.1. Place `insts.dat` alongside `.ksm`, `standard.bnk` alongside `.rol`, and a same-named `.ins` alongside original AdLib Tracker `.sng` when it needs one.

foobar2000 receives embedded VGM and VGZ GD3 tags, S98 and IMF tags, ADLIB header tags, DOSBox and Rdos capture tags, and the titles, credits, and comments exposed by AdPlug replayers. Game names appear as the album when the file supplies a game name in place of an album.

Compatible AdLib logs use the YMF262's register banks. Dual-AdLib logs can use both banks when they share the chip's single rhythm engine. Captures that require another sound chip or PCM sampling report a playback error.

## Build

Use Visual Studio 2026 C++ Build Tools and a foobar2000 SDK with the 2.25 interfaces. The project defaults to an SDK in the sibling `sdk` directory. You can pass `-FoobarSdk` to select a different location.

```powershell
git submodule update --init
.\build.ps1
```

The package contains x64 and x86 builds and is created at `build/foo_retrowave.fb2k-component`.

## GitHub releases

Install the Visual Studio ARM64/ARM64EC build tools and Windows 11 SDK support alongside the x86/x64 tools. Run `./build.ps1 -Release` to build all three Windows targets. The build writes `foo_retrowave.fb2k-component` and `foo_retrowave-source.zip` to `build/release/`. Attach both files to the same GitHub release. GitHub's generated source downloads contain the repository snapshot and its submodule references.

The source ZIP includes the project's source and build scripts, the third-party sources used by the build, and the required foobar2000 SDK files. To rebuild, extract both folders and run `./build.ps1 -Release` from the extracted `foo_retrowave` folder. It finds the included `sdk` folder alongside it.

## License

The original component code and build scripts use the [MIT License](LICENSE). The component statically links AdPlug and libbinio under LGPL-2.1-or-later. zlib and the foobar2000 SDK retain their own terms. See **Credits and licenses** in preferences for attribution and the package's `licenses/` directory for license notices.

When distributing the DLLs, supply the corresponding LGPL library sources and the material needed to relink them with modified versions of those libraries. The build requires the component source, the dependency revisions recorded in Git, and the foobar2000 SDK described above. [GNU LGPL linking guidance](https://www.gnu.org/licenses/gpl-faq.html#LGPLStaticVsDynamic)

The serial transport follows [SudoMaker's RetroWave protocol](https://github.com/SudoMaker/RetroWave/blob/master/RetroWaveLib/Protocol/README.md).
