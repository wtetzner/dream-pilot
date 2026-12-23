# DreamPilot

DreamPilot transfers standalone games and save data between your computer and
VMUs connected to a Dreamcast. The receiver can also manage files directly
between connected VMUs and browse and launch Dreamcast games installed on a
GDEMU SD card. The client connects to the Dreamcast receiver
over Ethernet, DreamPi, or a USB coder's cable.

## Release downloads

Extract the archive for your computer. Each archive includes the client,
`disc.cdi` for the Dreamcast, and `dream-pilot.elf` for loaders such as dcload-ip.

| Release asset | Contents |
| --- | --- |
| `dream-pilot-macos-universal.tar.gz` | `dream-pilot` for Apple Silicon and Intel Macs |
| `dream-pilot-linux-x86_64.tar.gz` | `dream-pilot` for x86-64 Linux (glibc, X11 or Wayland) |
| `dream-pilot-windows-x86_64.zip` | `dream-pilot.exe` for x86-64 Windows |

## Start the receiver

Plug your VMU into a controller. Start the receiver from a bootable disc,
an optical-drive emulator such as GDEMU, or a compatible loader. The receiver
detects the installed network hardware at startup and starts Ethernet or
offers to dial DreamPi when it finds a modem. The rear serial port can also
receive transfers, with or without network hardware installed.

For GDEMU, copy `disc.cdi` to the next available numbered folder
on the SD card and keep the filename `disc.cdi`. Select **DreamPilot** in your
menu or switch to that image with the GDEMU button.
[GDEMU image layout](https://gdemu.wordpress.com/details/gdemu-details/)

With dcload-ip, run `dc-tool-ip -t DREAMCAST_IP -x dream-pilot.elf` from the
extracted archive directory, using the loader's address for `DREAMCAST_IP`.
For a source build, use the receiver paths in [Build](#build).

### Broadband Adapter or LAN Adapter

Connect the adapter and your computer to the same IPv4 LAN. Leave the receiver
running and wait for its IPv4 address and attached VMUs to appear. The client
can discover the receiver on this LAN or connect directly with `--host`.

### DreamPi

1. Connect the Dreamcast modem to a running DreamPi setup with its phone
   cable and line-voltage inducer. Put your computer on the DreamPi's LAN.
2. Boot the receiver from `disc.cdi` or a compatible local loader. At the
   DreamPi prompt, press **A** on the Dreamcast controller to dial.
3. Wait for the receiver to show its IPv4 address and say it is ready. Use
   that address with `--host` for each command. The PPP link uses direct
   connections instead of LAN broadcast discovery.

```sh
./dream-pilot list --host DREAMCAST_IP A1
./dream-pilot push --host DREAMCAST_IP game.vms:A1
./dream-pilot pull --host DREAMCAST_IP downloaded.vms:A1
```

On a standard DreamPi LAN setup, use the IP the receiver displays. If
DreamPi uses its VPN, the receiver may show a tunnel address. In that case
use the Dreamcast LAN alias from DreamPi's log (the address in the
`Created alias interface` message, without `/32`).
[DreamPi LAN alias setup](https://github.com/Kazade/dreampi/blob/master/dreampi.py#L506-L517)

The client needs TCP access to the receiver on port 17421. Large files can
take several tens of seconds over the modem. If dialing fails or the line
drops, restart the receiver to dial again.

[DreamPi setup](https://github.com/Kazade/dreampi#how-to-install)

Use a trusted LAN. A device that can reach the receiver's TCP port can read
and write VMU files. Keep the port on your local network.

### USB coder's cable

Connect the Dreamcast end of the USB coder's cable to the rear serial port
and plug the USB end into your computer. Boot `disc.cdi` from a disc or an
optical-drive emulator such as GDEMU. Dcload-serial uses the same port, so
boot from the disc image for serial transfers. The receiver and client use
57600 baud, eight data bits, no parity, and one stop bit (8N1).

The client automatically checks common FTDI and CP210x USB serial adapters.
Pass `--serial DEVICE` to pick the port yourself or use another adapter.
Use the port name assigned by your computer.

| Platform | Example |
| --- | --- |
| macOS | `./dream-pilot list --serial /dev/cu.usbserial-1234 A1` |
| Linux | `./dream-pilot list --serial /dev/ttyUSB0 A1` |
| Windows | `.\dream-pilot.exe list --serial COM3 A1` |

### Clock and time zone

DreamPilot displays the Dreamcast's clock in the top-right corner. When an
IPv4 connection becomes available, the receiver queries Cloudflare's public
NTP service over UDP port 123. Failed requests retry after 5, 15, 30, 60,
120, then 300 seconds, repeating at the last interval if needed. After a
successful synchronization the receiver refreshes its time every six hours.
Transfers and controller navigation remain available while it waits for NTP.

The Dreamcast clock stores local time. DreamPilot defaults to UTC and includes
named IANA time zones with daylight-saving transitions and fixed UTC offsets
from UTC−12:00 through UTC+14:00, adjustable to the minute. On the receiver,
open the **Connection** tab and press **X** to choose a region and city or a
fixed offset. You can also use the **Clock** page in the desktop client. From the command line:

```sh
./dream-pilot timezone --list
./dream-pilot timezone
./dream-pilot timezone America/Los_Angeles
./dream-pilot timezone UTC+05:30
./dream-pilot timezone -- -08:00
./dream-pilot timezone --host DREAMCAST_IP Asia/Tokyo
```

The same commands can set a zone over a serial connection. When the receiver
has an NTP time sample, it adjusts the console clock to the selected zone,
including seasonal offset changes for named zones. Fixed offsets stay
constant year-round.

By default, DreamPilot also refreshes the BIOS clock checkpoint in system
flash after successfully setting the clock from NTP. This is the timestamp
the BIOS uses to decide when to ask the user to set the clock. It is also
refreshed when DreamPilot applies a new local time from a previous NTP sample.
On the receiver, press **Y** in the **Connection** tab to enable or disable
checkpoint updates. The desktop client's **Clock** page has the same
setting. From the command line:

```sh
./dream-pilot checkpoint
./dream-pilot checkpoint off
./dream-pilot checkpoint on
```

DreamPilot saves the zone and checkpoint setting in its own entry in the
Dreamcast's internal game-settings flash partition. It loads these preferences
at startup, before NTP synchronization begins. Reselecting already saved
preferences avoids additional flash writes. No VMU is required. If the
settings partition is unavailable or full, changes apply for the current
session and the receiver reports the save failure.

Each distinct checkpoint update appends a new BIOS system settings record
with the updated timestamp and the rest of the existing record intact.
The system settings partition has space for 254 records shared with other
BIOS and network settings. The six-hour refresh interval uses up to four
new records daily while DreamPilot runs continuously. DreamPilot does not erase or compact either partition.
When flash cannot accept further updates, the clock still synchronizes and
the receiver reports the checkpoint failure. A dead clock battery can still
cause the BIOS to ask for the date and time before DreamPilot runs.

[Dreamcast flash memory layout](https://mc.pp.se/dc/flashmem.html)

The checked-in zone data is generated from the public-domain IANA time zone
database. See [IANA time zones](https://www.iana.org/time-zones) and
[Cloudflare's NTP service](https://developers.cloudflare.com/time-services/ntp/usage/).

## Desktop client

Run `dream-pilot` without arguments (or open the executable) to launch the
Iced desktop application. The command-line interface is also available with
the same executable.

On macOS, the release archive also includes `DreamPilot.app`, which can be
opened from Finder. `make client` creates the local app bundle under `build/`.
Running the standalone `dream-pilot` executable without arguments launches
its matching app bundle when available. On Linux, the archive includes a
desktop entry and icon under `share/` for desktop integration. Install those
files into your desktop's data directory and make `dream-pilot` available on
`PATH` to use the launcher.

Use **VMU files** to discover a Dreamcast, select its VMU slots, upload games or
data, and download files. Use **Dreamcast games** to browse and launch games
while the Dreamcast is running DreamPilot.

Use **Manage GDEMU** to prepare or manage a GDEMU card on your computer. Select
the root of an existing FAT32-formatted card or an empty staging folder.
The game list can be edited, ordered, grouped into collections, and marked
with favorites. Import extracted GDI and CDI images, then save the card to
install the DreamPilot menu into slot 01 and update the catalog. Existing
menus and removed games are stored in a recovery directory on the card,
so you can recover them or remove the backup to reclaim space. Keep
`disc.cdi` from your release download next to the desktop executable, or
select the template image from a source build.

When saving the card, DreamPilot automatically detects Redump-style track
layouts in both newly imported and existing GDI images and converts them for
GDEMU. It checks the pause data before converting and reports an error if it
cannot safely remove it. Imported source images are preserved. Existing games
are converted one at a time, with enough free card space required for one
replacement image. Each replacement is verified before the original is freed
to reclaim space, preserving the game's metadata and position in the library.
GDIs already in the conventional format need no conversion. The first save of
a large Redump library can take a while.
See the [GDEMU image requirements](https://gdemu.wordpress.com/details/gdemu-details/)
and the [GDI conversion guide](https://github.com/SONIC3D/gdi-utils#manual-conversion-guide).

### Native GDEMU catalog

The desktop application writes `DREAMPILOT.TOML` to the SD card root and
embeds the corresponding catalog as `CATALOG.TOM` in the menu disc image.
Existing `VMUBRIDGE.TOML` catalogs are automatically migrated when saving the
SD card, preserving favorites and collections and keeping the old catalog in
the recovery backup.
Each game is identified by its numbered GDEMU folder. Collections are
user-defined, and a game can belong to multiple collections.

```toml
version = 1

[[games]]
slot = 2
title = "Soulcalibur"
favorite = true
collections = ["Fighting", "Multiplayer"]
```

On the Dreamcast, the native menu starts in the game browser. Use
**L** and **R** or **Start** to switch between Games, VMUs, and Connection.
Navigate with the D-pad or analog stick. In Games, press **A** to launch,
**X** to switch to Favorites (or back to All games when viewing Favorites),
and **Y** to browse collections. Left and right move a page at a time.
**B** goes back up to Collections from a collection's game list, or to
All games from the collection picker or the Favorites shortcut. When using
a modem, press **A** on the Connection tab to dial DreamPi.

## Manage VMUs on the Dreamcast

Switch to **VMUs** on the receiver and press **A** on a connected VMU to open
its file list. The list shows the file names, types, block counts, modification
dates, and available space on the card. Press **A** on a file for its VMS
header descriptions, animated icon, and 72×56 eyecatch (when present), plus
file actions. The eyecatch supports 16-bit direct color, a 256-color palette,
and a 16-color palette. Press **X** in file details to inspect the other VMS
header fields, including its icon palette, animation delay, eyecatch format,
stored CRC, declared data size, and reserved bytes. Icon frame delays use
1/30-second units. [Sega VMU Tutorial, VMT-18](https://dreamcast.wiki/wiki/images/a/ab/VMU.pdf#page=38)

Press **B** to go back one level.

- Select **Copy** or **Move** in the file actions, choose a destination VMU,
  and confirm the operation. Select **Delete** to remove a file after confirmation.
- To work with several files, use **X** in the list to mark or unmark each file,
  then **Y** to open the actions for the marked files.
- Choose **Copy all files** from the actions opened with **Y** to back up the
  contents of the VMU to another connected card.

The receiver shows available blocks on destination cards. By default, it
rejects conflicting destination files (including an existing VMU game).
Press **X** on the confirmation screen to allow replacements explicitly.
Copies preserve file names, types, timestamps, copy-protection flags, and
VMS data. A move removes each source file only after its destination copy
has been written and verified. A backup copies the files and their metadata
into the destination's filesystem. If a batch fails partway through, the
receiver reports how many files completed.

Keep both VMUs connected until the operation finishes. You can use these
features without a computer, network adapter, modem or serial cable. Retry
remote transfers after the local operation finishes.

## Use the command-line client

Run these examples from the directory containing the executable. On Windows,
use `.\dream-pilot.exe` in PowerShell. Run `./dream-pilot --help` for the command
list or `./dream-pilot push --help` for a command's options.

Each command accepts `--host HOST` for a direct network connection or
`--serial DEVICE` for a specific USB serial port. With neither option, the
client searches the LAN and USB serial ports concurrently. It uses Ethernet if
the same receiver answers over both. If different receivers answer, the client
prompts you to select one. In a script, specify the host or serial port.

Use `--port` to set the network port. It defaults to 17421. Network discovery
uses UDP. Slot queries, file listings, and transfers use TCP. When calling
Make, use `HOST` and `PORT` to set the network address and port.

### Upload a game or save

Give `push` a raw `.vms` file made of complete 512-byte blocks. Append a
slot such as `:B2` to choose the VMU. With a single file and no slot, the
client uses the sole occupied slot or prompts you to choose one.

```sh
./dream-pilot push game.vms
./dream-pilot push game.vms:B2
./dream-pilot push --data save.vms:A1
./dream-pilot push --no-replace game.vms:B2
```

From a source checkout, you can also upload with Make.

```sh
make push VMS=game.vms SLOT=A1
make push VMS=save.vms SLOT=A1 DATA=1
```

The VMS header contains the display title. The VMU directory stores a
separate filename, which defaults to the local basename without `.vms`,
converted to a safe name of up to 12 bytes. For a single upload, use
`--name` or `NAME` to override it, for example when a game expects a
particular save filename. Quote names that contain spaces.

Uploads install a standalone game by default. Use `--data` for a save or
other data file. A push replaces the installed game or a data file with the
same name. Use `--no-replace` or `REPLACE=0` with Make to fail on an existing
file and leave it intact. Standalone games occupy contiguous blocks starting
at block zero. The receiver checks the directory and FAT before writing and
verifies each block. Wait for the transfer to finish before removing the VMU.

### Transfer a batch

```sh
./dream-pilot push foo.vms bar.vms baz.vms:C2
./dream-pilot pull first.vms:A1 second.vms:B2
```

Pass several paths to `push` or `pull` to transfer them in argument order.
The client reserves any slots you specify, then assigns the remaining paths
to occupied slots in A1, A2, B1, B2, C1, C2, D1, D2 order. Each path uses a
different slot. `--no-replace` protects existing files across a push batch.
The client reports collisions and continues with the remaining slots.

### List and download files

```sh
./dream-pilot list A1
./dream-pilot pull downloaded.vms:A1
./dream-pilot pull --name 'USER SAVE' backup.vms:A1
```

`list` shows on-card filenames, file types, and block counts. `pull`
downloads the installed game by default. Use `--name` for a specific game
or save. For a raw name that cannot be typed as text, use the `--name-hex`
value shown by `list`. Slot and connection options work the same way as
for uploads.

The receiver follows the file's FAT chain and returns every block in
file order. The client checks the length and CRC and saves the complete
VMS. Omit the destination path to save using the on-card filename with
a `.vms` extension. Existing local files are protected from overwrites.

### Browse and launch GDEMU games

Boot DreamPilot from its disc image on the GDEMU. If you use openMenu or
GDmenu with a card-manager-generated game catalog in slot 01, DreamPilot
will load that catalog automatically.

```sh
./dream-pilot games list
./dream-pilot games launch 02
./dream-pilot games launch "Soulcalibur"
./dream-pilot games list --host DREAMCAST_IP
```

The modern menu uses its own TOML catalog, with compatibility for older
openMenu and GDmenu catalogs. The list shows numbered SD card folders and game titles. Titles are matched
case-insensitively. If several games have the same title, specify the
numbered folder instead. You can launch by folder number even without
a catalog.

On the Dreamcast controller, use **L**, **R**, or **Start** to switch
tabs. In Games, move through the list with the D-pad or analog stick.
Press **A** to launch, **X** for the Favorites shortcut, **Y** for collections,
and **B** to go back within the game browser.
The VMUs tab shows the attached memory cards and the Connection tab
shows the receiver's network and serial status.

While preparing a selected disc, DreamPilot displays a progress dialog with
an animated spinner. If drive initialization fails, the status at the bottom
of the screen includes the drive operation's result codes. Check whether the
same image works in another GDEMU menu if the failure persists.

To install DreamPilot as the default menu in slot 01, build a disc image
containing the catalog generated for your SD card:

```sh
make disc GDEMU_CATALOG=/path/to/DREAMPILOT.TOML
# Existing OPENMENU.INI and LIST.INI formats are also supported.
```

Rebuild with an updated catalog whenever you change the SD card's game
layout. Set GDEMU's `reset_goto=1` option in `GDEMU.INI` to select slot 01
after a reset.

The launcher uses the retail BIOS's disc boot path when supported. A manual
loader is available for other BIOSes and handles standard GD-ROM games and
MIL-CD images. Windows CE requires the BIOS path. Optional VGA, region-free
and in-game reset patches are currently unsupported.

## Build

From the repository root, run:

```sh
make -j8
```

The first build needs internet access, GNU Make, Bash, Git, curl, a host C/C++
toolchain, and Rust 1.88 or later with Cargo. The build initializes the pinned
KallistiOS submodule, builds the SH-4 and ARM toolchains, and uses pinned
mkdcdisc and libisofs sources to package the receiver. Later builds reuse the
toolchains, SDK, and disc tools under `build/`. Cargo fetches the client's
dependencies on the first build. [KallistiOS toolchain prerequisites](kos/utils/kos-chain/README.md)

| Output | Use |
| --- | --- |
| `dream-pilot` (`dream-pilot.exe` on Windows) | Host command-line client in the repository root |
| `build/gdemu/disc.cdi` | Self-boot disc image |
| `build/dream-pilot.elf` | Receiver for loaders such as dcload-ip |
| `build/dream-pilot.bin` | Unscrambled raw receiver binary |
| `build/1ST_READ.BIN` | Scrambled binary for MIL-CD packaging |

Use `make client` for the host client alone or `make disc` for the receiver and
disc image. The desktop client also needs the receiver disc template when
preparing an SD card.

On Linux, run the desktop client in an X11 or Wayland session with the
appropriate desktop portal installed for native file dialogs.

## Test

```sh
make check
make check-receiver-ui
make check-gdrom-command
make check-vmu-target
make check-receiver-clock
make check-receiver-settings
```

The host tests cover discovery, slot selection, argument parsing, request and
response handling, whole-file download validation, and GDEMU catalog parsing
and launch commands. The receiver UI tests cover controller navigation,
filters, scrolling, launch suppression during active transfers, VMU file
selection, confirmation, and stale-card handling. The GD-ROM command tests
cover drive responses and recovery from timeouts. The VMU filesystem tests
use simulated cards to cover listing, VMS headers and artwork, copying,
moving, deleting, and file management failures. The clock tests cover NTP
packet validation, era rollover, retry timing, time-zone transitions, and
clock synchronization with simulated networking and RTC state. The settings
flash tests simulate one-to-zero writes, allocation, corruption, and interrupted
saves, and check that other game records are preserved. All of these run
without a Dreamcast or VMU connected.

## Build release assets

The **Release builds** GitHub Actions workflow runs on a `v*` tag push or
when started manually. Download its `release-assets` artifact and attach
the three platform archives and `SHA256SUMS` to the GitHub release.

Run `./build-releases.sh` to build the Dreamcast receiver once and bundle it
with all three clients under `build/release/`. The script attempts every
client build and reports any failures at the end. To build one archive, pass
`macos`, `linux`, or `windows`, for example `./build-releases.sh macos`.
CI builds the receiver on Linux and shares it with the client build jobs.

Client packages require the corresponding Rust target and the `rust-docs`
component for the library notices. The release script includes notices from
the locked Cargo dependencies. macOS requires both Apple Rust targets
and `lipo`. The Linux package uses `x86_64-unknown-linux-gnu` (glibc) for desktop windowing.
On macOS it uses `cross` and Docker unless a Linux cross-linker is configured.
The Windows client uses `x86_64-pc-windows-msvc`. On macOS, it builds with
`cross` and the local
`ghcr.io/cross-rs/x86_64-pc-windows-msvc-cross:local` image, which provides
the MSVC linker and Windows SDK. Set
`CROSS_TARGET_X86_64_PC_WINDOWS_MSVC_IMAGE` to use an existing image with
another tag or ID. Native Windows CI uses its installed MSVC toolchain.

The receiver build runs `make disc` with the pinned KallistiOS toolchain.
Each archive includes the receiver and client license notices. Release
packaging uses Python 3.

## License

Copyright 2026 Walter Tetzner. DreamPilot is licensed under the
[Apache License, Version 2.0](LICENSE).

See the [KallistiOS license information](kos/doc/LICENSE.md) for the SDK.
The Dreamcast UI embeds a Fira Sans bitmap font under the
[SIL Open Font License](receiver_font.LICENSE).
