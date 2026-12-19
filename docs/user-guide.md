<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Carryseed user guide

Carryseed runs the user space of an unmodified iOS firmware (iOS 27.2.1, iPhone 14) on an
Apple Silicon Mac, in its own Linux virtual machine, with no CPU emulation. It is a fork of
[iDroid](https://github.com/tiann/iDroid). This guide covers setting it up and using it. Building
from source for development is in [building.md](building.md).

## What you need

- An Apple silicon Mac with macOS 27 or newer. The iPhone 18 Pro and iPhone Duo
  need an M5 or later (see [Which models your Mac can run](#several-devices)); the other
  models run on any Apple silicon Mac.
- About 40 GB of free disk space and an internet connection for first setup.

## Set up

Open **Carryseed.app**. The app includes Linux and the helpers for networking,
sound and app installation. Docker and Xcode are only needed to build it yourself.
To build your own copy, follow the [Mac build guide](vm.md).

The first time, Carryseed asks which device to make: choose **iPhone** and click
**Create**, then **Start**. Carryseed starts Linux, downloads about 11 GB of firmware from Apple, prepares
iOS and boots the iPhone. An interrupted download can resume. The first boot
migrates the system apps and takes several minutes. The window switches to
the phone screen automatically. Later starts reuse the prepared system.

## Update Carryseed

Carryseed tells you when a newer version is out (it looks once a day as it opens;
**Carryseed > Check for Updates…** looks now), but it does not install it yet. Quit
Carryseed, then:

- With Homebrew: `brew update`, then `brew upgrade --cask everettjf/tap/carryseed`.
- Otherwise: download the newest `Carryseed-…-macos.zip` from the
  [releases page](https://github.com/everettjf/carryseed/releases/latest) and replace
  **Carryseed.app** in Applications.

Your devices and their iOS data stay as they are (they are in
`~/Library/Application Support/Carryseed`): nothing is downloaded or prepared again.
**Carryseed > About Carryseed** shows the version.

## Several devices

With one device, Carryseed opens straight to its window, and starts it if it was
running when you last quit. With several, it opens the ones that were open then and
starts them.

The Carryseed window (**File > Devices** or **Window > Devices**, Shift-Command-2) lists your devices
on the left: each one's name and whether it is running, stopped or not set up
yet. Select one to see it on the right, with **Start** (or **Show Window** and
**Stop** while it runs), its memory and CPUs, and **Rename**, **Duplicate**,
**Show in Finder** and **Move to Trash**. Each device runs in a window of its
own that shows only its screen. A right-click on a device in the list offers the
same commands, and on the empty part of the list **New Device**.

**File > New Device** (Command-N), or **New Device** under the list, shows the
models you can add; each says what its first start downloads:

| Model | System | Notes |
| --- | --- | --- |
| iPhone 14 | iOS 27.2.1 | Any Apple silicon Mac. Camera, rotation, packages and tweaks. |
| iPhone 18 Pro | iOS 27.2.1 | Needs a Mac with an M5 or later (see below). 1206×2622. Camera. No packages. |
| iPhone Duo | iOS 27.2.1 | Needs a Mac with an M5 or later. Folds and unfolds (see below). Camera on the outer screen. |
| iPad mini | iPadOS 27.2.1 | Any Apple silicon Mac. 6th generation, Wi-Fi. |
| iPad Air | iPadOS 27.2.1 | Any Apple silicon Mac. 11-inch (M4), Wi-Fi, 1640×2360. |
| Apple Watch Series 9 | watchOS 27.2 | Any Apple silicon Mac. |

**Which models your Mac can run.** Carryseed runs iOS's code directly on the
Mac's processor, so the Mac's chip must have the instructions that iOS is built
with. The iPhone 18 Pro and iPhone Duo are built for a newer chip than the
other models:

| Mac's chip | iPhone 14, iPads, Apple Watch | iPhone 18 Pro, iPhone Duo | What the chip lacks |
| --- | --- | --- | --- |
| M1, M2, M3, M4 | Yes | **No** | CSSC, PAuth_LR, CPA |
| M5 | Yes | Yes, since 0.8.14 | PAuth_LR, CPA (Carryseed replaces them) |
| M6 | Yes | Yes | Nothing |

- **CSSC** (Armv8.9: `abs`, `cnt`, `ctz`, `smax`, `smin`, `umax`, `umin` on
  general registers) is the one that decides. This generation's system
  libraries use it in some 680,000 places and there is no single older
  instruction that does the same, so a chip without it (M1 to M4) cannot run
  these two models.
- **PAuth_LR** (Armv9.5: `pacibsppc`, `autibsppc`, `retabsppc`, which sign a
  return address together with the place that signed it) and **CPA** (Armv9.5:
  `addpt`, `subpt`, `maddpt`, `msubpt`, checked pointer arithmetic) are used
  in some 26 million places. Only the M6 has them. Since 0.8.14 Carryseed puts
  plain instructions (`nop`, `ret`, `add`, `sub`, `madd`, `msub`) in their
  place, which do the same here because pointer signing is off; that is what
  lets an M5 in. Before 0.8.14 these two models needed an M6.

Carryseed asks the Mac itself and keeps no list of chips: on a Mac that
cannot run a model, New Device dims it with "Needs a newer Mac", and a device
of such a model copied from another Mac does not start. To ask yourself, run
`sysctl hw.optional.arm.FEAT_CSSC` in Terminal: `1` means the iPhone 18 Pro
and iPhone Duo will run. The project has checked the M6; the M5 has not been
tried by the project itself yet, so if a device does not start there, please
open an issue.

**Location** in New Device says where the device's disk goes. It is Carryseed's
own folder on this Mac unless you pick **Choose…** and a folder, on an external
disk for example: the disk, which holds iOS and all the device's apps and files,
then goes in a folder named `Carryseed` inside the one you chose. The volume has
to be formatted as APFS. Carryseed offers the folder you chose last again the
next time. While that disk is not connected the device stays in the list as
"Storage not connected" and cannot start; connect it and it is as it was. macOS
may ask once to let Carryseed use files on a removable volume or in Desktop or
Documents.

To take a device you already have to another place, stop it, select it and click
**Move…**: choose where, as in New Device, and its disk goes there. On the same
volume that is immediate; to another volume the disk is copied, with a bar that
shows how far it is and a **Cancel**. The device stays as it was until the copy
is whole, so a move that is cancelled, fails or is cut off loses nothing. Carryseed
says so first when the other volume has too little room.

To get a second iPhone without downloading iOS again, select your
iPhone, stop it, then click **Duplicate**. Each device has its own apps, files
and settings, and they run side by side. A copy is made beside the device
it is a copy of, on the same volume.

With one device, Carryseed opens it directly. With several, it opens again the
ones running when you quit, or else the device list. Closing a device's window
stops that device.

Each running iPhone uses its memory setting plus 2 GiB for graphics. If your
Mac runs low on memory, stop an iPhone or lower its memory for the next start.

### Apple Watch

Choose **Apple Watch** in New Device for an Apple Watch
Series 9 (41 mm) with watchOS 27.2. Its first start downloads about 5 GB from
Apple and needs about 18 GB of disk. It runs on its own, not paired with an
iPhone, and uses 4 GiB of memory plus 2 GiB for graphics.

| On the Mac | On the watch |
| --- | --- |
| Click, drag | Tap, swipe |
| Scroll wheel or two-finger scroll | Turn the Digital Crown |
| **Home** (toolbar) | Press the Digital Crown |
| **Side Button** (toolbar) | Press the side button |

Like a real watch, the screen goes dark when idle; press **Home** or **Side
Button** to wake it.

### iPhone Duo

Choose **iPhone Duo** in New Device for Apple's foldable iPhone with iOS 27.2.1
(24B91034, its own build). Its first start downloads about 12 GB from Apple and
needs about 36 GB of disk. It starts folded, on its outer screen (1398×2034).
Choose **Device > Unfold** (⌥⌘F), or click the fold button at the top of its
window, to open it flat: iOS moves to the inner screen (2853×2007) with its
wide layouts, and the window opens with it, about the crease. **Fold** shuts it
again. To hold it part of the way, click **Hinge** beside the fold button and
drag the slider from shut to flat (it holds at shut, half open and flat), or
choose **Device > Hinge**: the window shows the phone as far open as its hinge
is, and clicks land where the picture shows them. Part open, iOS chooses the
screen: shut from flat it stays on the inner one down to about 30 degrees, and
opened slowly from shut it stays on the outer one, with the phone's other half
showing beside it, to about 150. The device remembers how you left it. Its camera works folded, on the outer screen;
unfolded, Camera shows a black preview for now.

### iPad

Choose **iPad mini** (6th generation) or **iPad Air** (11-inch, M4) in New
Device for an iPad with iPadOS 27.2.1. The first start downloads about 10 GB
(mini) or 11 GB (Air) from Apple and needs about 35 to 40 GB of disk. The
window (1488×2266 or 1640×2360) turns with **Device > Rotate Left** and
**Rotate Right**, and iPadOS lays out apps for landscape. Their camera works
(see Camera below). Packages and tweaks work on them since 0.9.3.

## Use it

| On the Mac | On the iPhone |
| --- | --- |
| Click, drag | Tap, swipe |
| Option-drag, or Device > Two-Finger Drag | Pinch and rotate |
| Swipe on a Magic Mouse or trackpad | Drag a finger from the pointer: pan a map, scroll a list, turn a page |
| Option-swipe on a Magic Mouse or trackpad, or pinch on a trackpad | Pinch about the pointer (up zooms in) |
| A mouse's scroll wheel | Scroll |
| Typing | The keyboard, including Command-C/X/A |
| Command-V, or **Paste** in the toolbar | Paste; what you copied on the Mac comes along (see below) |
| Shift-Command-H | Home |
| Command-L | Side button: lock, and turn the screen off |
| Click on a screen that is off | Wake it, as the side button does |
| Command-Up / Command-Down | Volume (the level shows at the left edge) |
| Command-O | Install an app |
| Command-Left / Command-Right, or Device > Rotate Left / Right | Turn the phone: apps with a landscape layout turn with it |
| The toolbar's Tilt button | How the phone is held: Lean to a side, how Upright, Level, and Shake |
| Option-Command-Left / Right / Down, or Device > Tilt Left / Tilt Right / Hold Level | Lean the phone 15 degrees more to a side; hold it level again |
| Control-Command-Z, or Device > Shake | Shake the phone |
| Command-comma | Settings (battery level and charging) |

The toolbar has the same commands. iOS starts at its Lock Screen: swipe up from the bottom to
open it (there is no passcode). The volume is iOS's own: the buttons and Control Center set the
level of the sound you hear. iOS takes the Mac's time zone from the Mac app.

**Copy on the Mac, paste in iOS.** Copy text or a picture on the Mac, click in the device's
window where it should go, and press Command-V: Carryseed puts it on iOS's clipboard and
pastes it, without anything coming to the front. Command-V pastes whatever was copied last:
if you copied inside iOS with Command-C or Command-X after copying on the Mac, it is iOS's own
that is pasted. **Paste** in the toolbar always takes the Mac's. Text up to 64 KB and pictures
up to 16 MB (as PNG) go across; files and other kinds do not, and nothing goes from iOS to the
Mac. Copying by touch inside iOS (Copy in a menu) is not noticed, so after that use iOS's own
Paste menu rather than Command-V if the Mac's clipboard has changed too. Not on Apple Watch.

## Location

iOS has no GPS here; the Mac app gives it a position. Choose it in Settings > Device > Location
(or Device > Location):

- **Custom** (the default): iOS is at Waikiki, Honolulu, until you choose a place on Apple's map
  (Choose on Map…: click the map, drag the pin, or search for a place) or type a latitude and
  longitude. Carryseed reads nothing of where you are, so macOS asks nothing.
- **This Mac's Location**: macOS asks, when you choose it, whether Carryseed may use your
  location. If you decline, allow it later in System Settings > Privacy & Security > Location
  Services.
- **None**: iOS gets no position.

Each iOS app still asks for permission the first time, as on a phone.

## Compass

A Mac has no motion sensors, so iOS sees a phone held still, tilted up a little (the
toolbar's Tilt button, Device > Tilt Left, Tilt Right and Shake, and the `carryseed tilt`
and `shake` commands move it, see [Agents](agents.md)). Its top points
the way Settings > Device > Heading says (degrees from magnetic north). Compass and the
apps that use the heading follow the slider as you move it.

## Camera

Choose **Settings > Device > Camera** in Carryseed. Both iOS lenses share one
1280 × 720 source for preview, photos and recordings. The iPhone 14, iPhone 18 Pro,
iPhone Duo (folded) and the iPads have a camera.

- **This Mac's Camera** uses the default camera while iOS has a stream open.
  Allow access when macOS asks. You can change this later in System Settings >
  Privacy & Security > Camera.
- **Video File…** lets you choose a movie. It loops at its original speed and
  is cropped to fill the frame. Carryseed remembers the path, so keep the file in place.
- **None** sends no frames. This is the default when the Mac has no camera,
  and the Mac camera option is then disabled.

## Install an app

Carryseed installs unencrypted `.ipa` files: apps you build yourself or open-source apps. Apps
downloaded from the App Store are encrypted and do not run: Carryseed says so when you add one,
before installing anything.

- Drop one or more `.ipa` files onto the window, or choose Device > Install App… (Command-O), or
  open the files with Carryseed from Finder. Several install one after another; the window shows
  which one is installing ("2 of 3") and lists any that failed, with the reason.
- Installing an app that is already installed updates it and keeps its data.

The new icon appears on the Home Screen when installation finishes. The **Apps** menu lists the
apps you installed: open one, or uninstall it (the app and its data are removed). `guest/hello` is a minimal
sample app (`scripts/build-hello.sh` builds `build/hello/CarryseedHello.ipa`).

## Packages and tweaks (Irisin)

Settings > Packages chooses the kind of packages, **Off** by default: **Rootless** installs the
Irisin package manager (since 0.10; a device set up before keeps Sileo) and the rootless Procursus packages, with **Tweaks** loading the tweaks you
install into SpringBoard and every app; **RootHide** installs RootHide's, with tweaks only in the
apps you pick with **Choose Apps…**. One kind at a time: to change, remove the packages first. Each
asks before it turns on, and a change applies when iOS restarts. How to set them up and use them is in [Packages and tweaks](packages.md).

## Let an AI operate it

A program you run on the Mac, such as Claude Code, can look at a device's screen and operate
it for you. Turn it on in **Settings > Agents**, run `carryseed skill install` to teach your
agent the `carryseed` command (or connect it to `carryseed mcp`), and ask: see
[Agents](agents.md).

## Develop tweaks

A device is also a place to write tweaks (0.9): build one on the Mac, `carryseed tweak install`
it, and a few seconds later the command says whether SpringBoard came up with it, with the
change on the screen. `carryseed log` reads what SpringBoard and apps print, and a tweak that
crashes SpringBoard is taken out again. By hand, or with a coding agent doing the loop. Turn
on **Develop on this device** in the device's **Settings > General** and see
[Developing tweaks](tweak-development.md).

## Reach the device from the Mac

With the `carryseed` command (it comes with **Settings > Agents**, see [Agents](agents.md)):

- `carryseed forward port=N` joins a port of this Mac to TCP port N of the device, until the
  device stops. With the OpenSSH package installed, `carryseed forward port=22` and
  `ssh -p 10022 mobile@127.0.0.1` log in with a key (since 0.10.10): see
  [Packages](packages.md#reach-a-port-of-the-device-from-the-mac).
- `carryseed crash list` and `carryseed crash show` read iOS's crash reports (since 0.9.11): why
  a process ended and where, see [Developing tweaks](tweak-development.md#reading-a-crash-report).
- `carryseed exec`, `push` and `pull` run a program in iOS and copy files in and out.

The IDE, terminal, process viewer, file manager and SSH server that run inside a device, with
their projects and how to install them, are in [Tools on the device](device-tools.md).

## Stop, restart, start over

Quit Carryseed to shut down Linux. Open it again to resume using your iOS data.
Settings > General shows the CPU and memory allocation and the space used by
`~/Library/Application Support/Carryseed/Devices/<UUID>/data.img` (or, for a device given
another Location, `Carryseed/<UUID>/data.img` in the folder chosen). This sparse disk grows as
needed up to 64 GiB. Resource changes apply at the next start.

**Reset iOS… permanently deletes all apps, files and settings on the built-in
disk.** After confirmation, Carryseed stops Linux, removes the disk and starts
setup again. Back up anything you need first.

## What works

iOS draws with Metal on your Mac's GPU, and the screen goes straight into the window
([details](mac-gpu.md)). Most system apps open and work, Maps included; Weather opens but shows
no forecasts. Alerts of iOS's own appear when they are due (a timer in Clock); notifications
an app's server sends (push) were not tested, so do not count on them. There is no Apple Account sign-in, so the App Store, iCloud and
FaceTime do not connect. The full list is in [KNOWN-ISSUES.md](../KNOWN-ISSUES.md#carryseed-on-the-mac).

## If something goes wrong

If Linux stops unexpectedly, choose **Show Log** to inspect
`~/Library/Logs/Carryseed/<UUID>/vm.log` and **Restart** to try again. The previous
run is saved as `vm.previous.log`. Check free space and internet access if
setup stalls. If the app says it is incomplete, download it again. The GPU side writes
`~/Library/Logs/Carryseed/<UUID>/gpu-host.log`.

Report problems at <https://github.com/everettjf/carryseed/issues> with relevant
log lines after removing any private information.
