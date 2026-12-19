<h1 align="center">Carryseed</h1>

<p align="center">
  Run the user space of an unmodified iOS on an Apple Silicon Mac.<br>
  No CPU emulation. Based on <a href="https://github.com/tiann/iDroid">iDroid</a>.
</p>

<p align="center">
  <b>English</b> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="https://carryseed.com/">Website</a> ·
  <a href="https://carryseed.com/docs/">Docs</a> ·
  <a href="https://carryseed.com/blog/">Blog</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="PLAN.md">Plan and roadmap (Chinese)</a> ·
  <a href="KNOWN-ISSUES.md">Known issues</a> ·
  <a href="tools/mac-panel/README.md">mac-panel</a> ·
  <a href="https://t.me/carryseed">Telegram</a> ·
  <a href="https://discord.gg/qBrwsf8aF3">Discord</a>
</p>

---

Carryseed (carry + seed) is a seed you carry with you: the same iOS, planted on whichever computer
you take it to. It was called Pipsill until its 0.1.0 release.

## Thanks to iDroid

Carryseed exists because of [iDroid](https://github.com/tiann/iDroid) by
[tiann](https://github.com/tiann) and its contributors. Everything that makes iOS run here comes
from it: `ikernel`, which stands in for Apple's XNU kernel and answers every system call iOS
makes; `fwprep`, which prepares the firmware; and the Linux service Carryseed runs on. Thank you for
building it and publishing it under the GPL. Their full history is kept in this repository, and
each commit keeps its author.

## An independent fork

Carryseed brings iDroid's work from Android phones to the Mac. It changes the kernel, the
firmware tools and the Linux service, and adds a Mac app and the Mac's GPU, so these changes are too
large and too specific to go back upstream. Carryseed therefore develops on its own as an
independent fork. It picks up upstream fixes when they matter here, and it is not iDroid: please
report problems with Carryseed here, not to iDroid.

> **Work in progress.** Carryseed contains no Apple software: on first start it downloads the
> firmware directly from Apple's servers.

## Platform

Carryseed runs on macOS on Apple Silicon, and only there. The app starts its own small arm64
Linux VM (libkrun on Apple's Hypervisor framework, Debian inside) where iOS runs; nothing else
needs installing. iOS draws with Metal on the Mac's GPU, and the picture goes straight into the
app's window.

## What it can do

- iOS 27.2.1 (iPhone 14) boots to the Home Screen in under 10 seconds after the first setup.
- A native Mac window (`mac-panel`): touch with the mouse, drag and pinch with a Magic Mouse or trackpad (or Option-drag),
  your Mac's keyboard as a hardware keyboard, Home / power / volume buttons, sound through the
  Mac's speakers, and a settings window for the battery level and charging.
- Install your own unencrypted `.ipa` apps by dropping them on the window.
- All 49 built-in apps open, and the Home Screen has its wallpaper.
- Packages and tweaks (0.4): the [Irisin](https://github.com/Lakr233/Irisin) package manager
  (since 0.10; a device set up before keeps Sileo) with rootless
  Procursus packages, and tweaks loaded into SpringBoard and apps with ElleKit. Both are off until
  you turn them on in Settings > Packages ([guide](docs/packages.md)).
- Develop tweaks (0.9): build one on the Mac, and `carryseed tweak install` puts it into a device,
  restarts SpringBoard and says whether it loaded; a tweak that crashes SpringBoard is taken out
  again, and `carryseed log` reads what SpringBoard and apps print. Two examples are in
  [examples/tweaks](examples/tweaks) ([guide](docs/tweak-development.md)). With the
  [mtweak](https://mtweak.dev/docs/agent/) skill, a coding agent does most of the work: open
  an app's page and say what should change
  ([video](https://youtu.be/OD_8J5LhfQ4): a tweak for an iPhone Duo, made this way).
- Developer tools on the device (0.10): the open-source IDE
  [Apelin](https://github.com/owngoal-dev/Apelin) builds a tweak inside iOS, and a terminal
  (iGhostVT), a process viewer (Inspector) and a file manager (Fila) install from Irisin and
  work ([how to install and use them](docs/device-tools.md)). `carryseed forward` joins a port of the Mac to a
  port in the device, so `ssh`, `scp` and `sftp` reach the OpenSSH package's server on port 22.
- Crash reports (0.9.11): when a process of iOS dies, `carryseed crash list` and
  `carryseed crash show` say why, with the crashed thread's frames.

Graphics go through the Mac's own Metal, and video playback and recording through the Mac's
media engines. See [KNOWN-ISSUES.md](KNOWN-ISSUES.md) for what does not work yet.

## How it differs from the Xcode Simulator

The Simulator runs a build of iOS made for macOS, and you use it to run apps you build in Xcode.
Carryseed runs the binaries of Apple's unmodified iPhone firmware: the real SpringBoard, system
daemons, Lock Screen and built-in apps. They run natively on Apple Silicon, with a clean-room
kernel layer in place of XNU. So:

- It installs `.ipa` builds made for iPhone, not only Simulator builds.
- It behaves like a phone, not a development sandbox.
- It needs no Xcode and no SIP changes.

The trade-off: App Store apps are encrypted, so they don't run. For day-to-day app development,
the Simulator is still the better tool.

## How it differs from vphone-cli

[vphone-cli](https://github.com/Lakr233/vphone-cli) virtualizes a whole iPhone: it boots Apple's
own iOS kernel through Virtualization.framework's private research-VM support, so you have to
loosen SIP and AMFI to run it. Carryseed doesn't run the iOS kernel. It runs iOS's user space
with a clean-room kernel layer, inside a Linux VM started through the public Hypervisor framework
API. So it is a signed, notarized app that keeps your Mac's protections on.

The trade-off: vphone-cli has Apple's real kernel, while Carryseed re-implements that layer, so
what it doesn't cover yet is missing.

## Getting started

You need an Apple Silicon Mac with macOS 27 or later (16 GB of memory recommended) and about 40 GB
of free disk. **No need to turn off SIP** (System Integrity Protection), no kernel extensions and no
administrator password: Carryseed is an ordinary app, running iOS in a virtual machine through
Apple's own Hypervisor framework.

**1. Install Carryseed** with [Homebrew](https://brew.sh/), or download it from the
[latest release](https://github.com/everettjf/carryseed/releases/latest) and move it to
Applications. It is signed and notarized, and tells you when a new version is out.

```sh
brew install --cask everettjf/tap/carryseed
```

**2. Open Carryseed.** The first start downloads the firmware (~11 GB) from Apple's servers and
sets up iOS, which takes a few minutes; later starts take seconds.

![First run: download the firmware from Apple, prepare it with fwprep, boot to the Home Screen](site/static/diagrams/first-run.svg)

The [user guide](docs/user-guide.md) explains each step, the controls, installing apps and what
to do when something goes wrong. To build the app yourself (Docker is needed for building only),
see [docs/vm.md](docs/vm.md).

If Carryseed is useful to you, please ⭐ [star it on GitHub](https://github.com/everettjf/carryseed):
it helps others find the project.

## Roadmap

| Version | Goal |
| --- | --- |
| 0.1.x | First public release: iOS boots on the Mac, the built-in apps work, your own `.ipa` apps install, with the wallpaper and the rest of the look |
| 0.2.x | The Mac's GPU: iOS draws with Metal and OpenGL ES on the Mac's GPU, video goes through the Mac's VideoToolbox, one libkrun VM on macOS 27; better app installing (a queue with progress, a list of installed apps with uninstall and update) and a proper iOS shutdown |
| 0.3.x | Metal straight to Metal: iOS's Metal runs on the Mac's Metal with no Vulkan in between, so apps open about a quarter sooner and use less CPU; Safari videos play and camera recordings save |
| 0.4 | Packages and tweaks, the rootless way, both off until you turn them on: the Sileo package manager with Procursus packages (downloaded from their projects when you turn it on), and tweaks loaded into SpringBoard and apps, with a safe mode that names a tweak that crashes |
| 0.5 | Packages the RootHide way, as a choice beside rootless (one at a time, with a remove): tweaks go only into the apps you pick |
| 0.6 | Hardware and system interfaces: turn the phone to landscape, background apps closed when memory runs low as on an iPhone, and the network calls apps still missed |
| 0.6.x | 0.6.2 a sign-off check for pull requests; 0.6.3 several iPhones side by side; 0.6.4 an Apple Watch beside them; 0.6.6 the iPhone Duo, folded (0.8.5: it unfolds onto its inner screen; 0.8.7: its hinge holds anywhere between, and the window folds with it); 0.6.7 an iPad, a faster boot and 120 Hz; 0.6.8 a home window that lists your devices; 0.6.9 fixes from upstream iDroid (non-English keyboards, deleted system apps that came back, Books, more IPAs install); 0.6.10 a model list (iPhone 14 Plus, iPhone 18 Pro and Pro Max added), each offered where your Mac can run it; 0.6.11 an iPad Air (0.8.8: the iPads have a camera); 0.8.9: Macs with an M1 no longer show a black window |
| 0.7 | An AI that works your iPhone for you, part one: a local MCP server (off until you turn it on) lets an agent such as Claude Code see a device's screen, read its text, and tap, swipe, type and open apps ([docs/agents.md](docs/agents.md)). 0.7.1: `carryseed skill install` gives your agent the [skill](skills/carryseed/SKILL.md), and the command also starts and stops devices and installs apps |
| 0.8 | Part two, visible and safe: the device's window shows what the AI does and has a Stop button; Carryseed asks you before the AI pays, sends or deletes; you can keep apps from it; it types in any language |
| 0.9 | A place to develop tweaks, on an iPhone Duo first: build one on the Mac, `carryseed tweak install` puts it into a device and says whether SpringBoard loaded it, a tweak that crashes SpringBoard is taken out again, and `carryseed log` reads what SpringBoard and apps print ([docs/tweak-development.md](docs/tweak-development.md)). 0.9.11: crash reports (`carryseed crash`). 0.9.12: a device comes back when iOS restarts itself |
| **0.10** | **Developer tools on the device itself** (current): Irisin is the package manager for new setups (0.10.0); the on-device IDE Apelin builds a tweak (0.10.1); `carryseed forward` joins a port of the Mac to one in the device (0.10.2); the terminal iGhostVT, the process viewer Inspector and the file manager Fila work (0.10.3, 0.10.4), their extensions too (0.10.5); terminals have their names (0.10.6); a program's own Mach exception handlers are asked when it faults (0.10.7, 0.10.9); and the OpenSSH package's server answers on port 22 (0.10.10) |
| 0.11 | Talk to it (the Mac's own speech recognition), and a built-in assistant with your own API key |
| 1.0 | Stable: updates itself, snapshots of the iOS data you can go back to, and the known issues that can be fixed, fixed |

Details are in section 8 of [PLAN.md](PLAN.md).

## How it works

iPhones and Apple Silicon Macs share the arm64 architecture, so only the kernel is replaced:

![How Carryseed works: Carryseed.app starts a Linux VM with libkrun where unmodified iOS processes run natively and ikernel answers their system calls; their Metal calls go over vsock to gpu-host on the Mac, which runs them on the Mac's own Metal and shows the screen in the app's window; Irisin, Procursus packages and ElleKit tweaks can run in iOS when turned on](site/static/diagrams/architecture.svg)

- **`ikernel` plays XNU.** Every system call iOS makes is intercepted via Linux `seccomp` and
  answered by `ikernel` (BSD calls, Mach IPC, IOKit, and more).
- **Real processes.** Each iOS process is a Linux process in the VM, sharing kernel
  state through shared memory.
- **Metal on the Mac's GPU.** iOS's Metal driver hands its work to `ikernel`, which passes it
  over vsock to `gpu-host` on the Mac. `gpu-host` runs those calls on the Mac's own Metal, with
  no translation in between, and draws the screen straight into the app's window. OpenGL ES runs on top of Metal, and video
  goes through the Mac's VideoToolbox.
- **Hardware described, not emulated.** The display, touch, keys, speaker and battery are
  exposed to iOS as its own devices and connected to the Mac over local links.
- **Packages and tweaks, rootless (0.4).** When you turn them on, Carryseed downloads the
  Procursus bootstrap and Irisin (since 0.10; Sileo before) from their projects and unpacks them
  into `/var/jb` on the data disk; Irisin installs packages, and ElleKit loads tweaks into SpringBoard and the apps.
  `ikernel` gives dpkg what it needs (`#!` scripts, the package paths); no jailbreak is involved.
- **One small VM.** The app's `krun-vm` boots the Linux VM with libkrun on Apple's Hypervisor
  framework; its RAM is shared memory that `gpu-host` maps too, and its network goes through
  gvproxy.

![One system call, step by step: svc #0x80, trapped by seccomp, answered by ikernel, result back in the registers](site/static/diagrams/system-call.svg)

For details see [docs/architecture.md](docs/architecture.md) (iDroid's, which Carryseed shares)
and [docs/mac-gpu.md](docs/mac-gpu.md) for the VM and the GPU path on the Mac.

## Documentation

The documentation is also on the website, at [carryseed.com/docs](https://carryseed.com/docs/),
built from these files.

| Document | Contents |
| --- | --- |
| [docs/user-guide.md](docs/user-guide.md) | Setting up and using Carryseed |
| [docs/packages.md](docs/packages.md) | Packages and tweaks: Irisin (Sileo before 0.10), Procursus and ElleKit (0.4) |
| [docs/tweak-development.md](docs/tweak-development.md) | Developing tweaks on a device: install, logs, examples (0.9) |
| [docs/device-tools.md](docs/device-tools.md) | Tools on the device: Irisin, Apelin, iGhostVT, Inspector, Fila, Xrash, OpenSSH (0.10) |
| [docs/how-it-works.md](docs/how-it-works.md) | How Carryseed runs iOS, in ideas |
| [docs/mac-architecture.md](docs/mac-architecture.md) | The pieces on the Mac and in the VM, and how they connect |
| [docs/vm.md](docs/vm.md) | Building Carryseed.app yourself |
| [docs/mac-gpu.md](docs/mac-gpu.md) | The VM and the GPU path on the Mac |
| [PLAN.md](PLAN.md) | Carryseed's design on the Mac, measurements, milestones and roadmap (Chinese) |
| [tools/mac-panel/README.md](tools/mac-panel/README.md) | The Mac app: building, controls, battery settings |
| [docs/building.md](docs/building.md) | Building from source and host-side firmware setup |
| [docs/development.md](docs/development.md) | Tests, `ikernel` options, panel and audio tools, debugging |
| [docs/architecture.md](docs/architecture.md) | System internals and host links |
| [KNOWN-ISSUES.md](KNOWN-ISSUES.md) | Known issues |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Licensing rules, DCO sign-off and clean-room policy |

Carryseed is for the Mac only: iDroid's Android app is not part of it. The GPU path (`gpu/`) is
iDroid's, carried over to the Mac's GPU ([docs/mac-gpu.md](docs/mac-gpu.md)).

## Legal

Carryseed is an independent project, not affiliated with or endorsed by Apple, Google, or the
iDroid project. iOS, iPhone and Mac are trademarks of Apple Inc.

This repository contains no firmware and no code of Apple's. `kernel/gen/` holds names of
system calls and MIG routines taken from the tables in Apple's open-source XNU;
`gpu/bundle/compat/` declares a few calls and records as those sources give them, and names
one class of the firmware's IOGPU framework, for the link.

## License

Copyright (C) 2026 the iDroid authors and the Carryseed contributors (each commit's author, in
the git history).

Carryseed is free software: you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation, either version 3 of the
License, or (at your option) any later version ([LICENSE](LICENSE)). It is distributed in the
hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. Each source file names its license on its
first line (`SPDX-License-Identifier`).

As iDroid's license asks under section 7(e) of the GPL, Carryseed does not use the name "iDroid"
or its picture as its own ([TRADEMARKS.md](TRADEMARKS.md)); the name appears here only to say
where Carryseed comes from.

Other people's work in the repository stays under its own license:

- `gpu/patches/` holds changes to `reims-vgpu` and `metal2vulkan`, which are their authors'
  under the GNU GPL (version 2 or later) or LGPL (version 3 or later); the patches, and
  `gpu/bundle/compat/`, carry those licenses (`GPL-2.0-or-later OR LGPL-3.0-or-later`).
- `tools/fwprep/aea/` is blacktop's, under the MIT license
  ([its LICENSE](tools/fwprep/aea/LICENSE)).

Contributions are under the license of the files they change, signed off under the Developer
Certificate of Origin: [CONTRIBUTING.md](CONTRIBUTING.md).
