<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Developer tools on the device

Since 0.10 the open-source tools that tweak developers run on a jailbroken iPhone run inside a
Carryseed device: a package manager, an IDE, a terminal, a process viewer, a file manager and
an SSH server. None of them comes with Carryseed. Each is downloaded from its own project when
you install it, and each has its own license.

This page says what each one is, where it comes from, how to install it and what was tried.
What each is for in tweak work, on a jailbroken device too, is on Modern Tweaks:
[Tools on the device](https://mtweak.dev/docs/setup/tools/).
Everything here was tried on an iPhone Duo with rootless packages; where a RootHide device was
tried too, the line says so.

## Before you start

1. Update to Carryseed 0.10.10 or later.
2. Use a device whose packages are set up on 0.10 or later. A device set up before keeps
   Sileo, which works too but has none of OwnGoal's repositories added; a new device is the
   short way.
3. In the device's **Settings > Packages**, choose **Rootless**, turn on **Tweaks**, and choose
   **Restart iOS** ([Packages and tweaks](packages.md)).
4. For the commands on this page, turn on **Let agents control devices** in
   **Settings > Agents**. The `carryseed` command comes with the app
   ([Agents](agents.md)).

All of these are off by default.

## The tools

| Tool | What it is | Project | Where it installs from |
| --- | --- | --- | --- |
| Irisin | Package manager | [Lakr233/Irisin](https://github.com/Lakr233/Irisin) (MIT) | Carryseed downloads it when packages are turned on |
| Apelin | IDE: writes, builds and packages a tweak on the device | [owngoal-dev/Apelin](https://github.com/owngoal-dev/Apelin) (MIT) | OwnGoal Packages, in Irisin |
| iGhostVT | Terminal | [owngoal-dev/iGhostVT](https://github.com/owngoal-dev/iGhostVT) (MIT) | OwnGoal Packages, in Irisin |
| Inspector | Process viewer | [owngoal-dev/Inspector](https://github.com/owngoal-dev/Inspector) (MIT) | OwnGoal Packages, in Irisin |
| Fila | File manager | [owngoal-dev/Fila](https://github.com/owngoal-dev/Fila) (MIT) | OwnGoal Packages, in Irisin |
| Xrash | Crash report viewer | [owngoal-dev/Xrash](https://github.com/owngoal-dev/Xrash) (MIT) | OwnGoal Packages, in Irisin |
| OpenSSH | SSH server and client | [Procursus](https://github.com/ProcursusTeam/Procursus) | `apt`, in a shell |

OwnGoal Packages is the repository `https://apt.owngoal.dev`. Irisin offers it on its welcome
screens (**Add All**); to add it later, use the add button in Irisin's **Repositories** tab.

## Install one

In Irisin: find the package, open it, then **Install**, **Confirm**, **Open Queue**,
**Execute**. Its icon appears on the Home Screen when the queue finishes.

From the Mac, a package that `apt` knows installs with one command:

```sh
carryseed exec sh="apt install -y openssh"
```

## Irisin

It appears on the Home Screen on the first start after packages are turned on. It lists
repositories, installs, updates and removes packages, and shows updates on its **Dashboard**.
Since 0.10.8 its first launch no longer crashes. How to use it is in
[Packages and tweaks](packages.md#set-up-irisin).

## Apelin

An IDE that runs on the device: it downloads Apple's Command Line Tools (355 MB, from Apple,
no Apple Account), compiles inside iOS and packages the result.

1. Install **Apelin** and **Apelin Tweak Development**.
2. In Apelin, **Settings > Toolchains**, **+** > **From Apple…**, pick a version.
3. **+** > **New Project** > **Objective-C Tweak**.
4. From the chat's **…** menu, **Distribute…**, pick `rootless` or `roothide`, **Build**.

The steps in full, and how to install what it built, are in
[Developing tweaks](tweak-development.md#on-the-device-apelin).

Tried: the toolchain installs, the template builds, the tweak loads in SpringBoard (0.10.1).
Its **Chats** widget shows on the Home Screen (looked at in 0.10.14, RootHide; in 0.10.1 it
stopped as it started, which the extensions' fix in 0.10.5 covers). Not tried: Apelin's agent writing the code (it needs a model provider you sign in to),
Swift projects, building on a RootHide device.

## iGhostVT

A terminal. Open it and it gives a shell (`zsh`, as `mobile`) with the Procursus tools in its
`PATH`: `apt`, `dpkg`, the core utilities.

Tried, rootless and RootHide: it opens a shell (0.10.3); `tty` answers `/dev/ttys000` (0.10.6);
its extension, which shows the session beside the clock, runs (0.10.5). Not tried: its widget
on the Home Screen.

## Inspector

A process viewer. Open it and it lists every process with its memory and processor use
(0.10.4; before, it listed only its own daemon). Tried on rootless and RootHide.

Select a process for its threads, open files and ports, and its **Loaded Modules** (0.10.12):
every library in it, with a tweak's among them, which is how to see that a tweak loaded. Tried
on a rootless iPhone Duo: backboardd's list, and Notes' 1,593 with a tweak's library found by
name. **Threads** (names, states, priorities) and **Open Files** (files, TCP and UDP ports with
their peers, Unix sockets) work since 0.10.14: before, the first said "Couldn't Load This" and
the second was empty. Another process's thread names end at 15 characters (the host's limit;
iOS keeps 63).

In a shell, `ps -ax` as root lists the same processes.

## Fila

A file manager for the whole file system. Tried on rootless and RootHide: it opens and
browses (0.8.9 in 0.10.14 too). Not tried: its sharing over the network.

## Xrash

A viewer for crash reports. Tried on rootless and RootHide: it opens. From the Mac, the same
reports are read with `carryseed crash list` and `carryseed crash show`
([Reading a crash report](tweak-development.md#reading-a-crash-report)).

## OpenSSH: a shell and files from the Mac

Since 0.10.10 the package's server answers on port 22, and `carryseed forward` brings that port
to the Mac.

1. Install it and put your public key in the packages' home of `mobile` (on a rootless device
   that is `/var/jb/var/mobile`, not `/var/mobile`):

   ```sh
   carryseed exec sh="apt install -y openssh"
   carryseed push file=$HOME/.ssh/id_ed25519.pub path=/var/root/key.pub
   carryseed exec sh="mkdir -p /var/jb/var/mobile/.ssh"
   carryseed exec sh="cp /var/root/key.pub /var/jb/var/mobile/.ssh/authorized_keys"
   carryseed exec sh="chown -R 501:501 /var/jb/var/mobile/.ssh"
   carryseed exec sh="chmod 700 /var/jb/var/mobile/.ssh"
   carryseed exec sh="chmod 600 /var/jb/var/mobile/.ssh/authorized_keys"
   ```

2. Forward the port. Ports below 1024 get 10000 more on the Mac:

   ```sh
   carryseed forward port=22
   ```

3. Log in, or copy files:

   ```sh
   ssh -p 10022 mobile@127.0.0.1
   scp -P 10022 file.txt mobile@127.0.0.1:/var/jb/var/mobile/
   sftp -P 10022 mobile@127.0.0.1
   ```

Only this Mac reaches the port (127.0.0.1), and the forward ends when the device stops
([more on ports](packages.md#reach-a-port-of-the-device-from-the-mac)).

4. Act as root with `sudo` (0.10.11 and later), for example to install a package you copied
   over. It asks for `mobile`'s password, iOS's default `alpine`; `-t` gives it a terminal to
   ask on:

   ```sh
   scp -P 10022 tweak.deb mobile@127.0.0.1:/var/tmp/
   ssh -t -p 10022 mobile@127.0.0.1 'sudo dpkg -i /var/tmp/tweak.deb'
   ```

   The package's set-user-ID programs (`sudo`, `su`, `login`, `passwd`) run as root since
   0.10.11; on a device whose packages were set up before, they get their mode back at its next
   start.

Tried on a rootless iPhone Duo: a login with a key, with a terminal and without, `scp` in both
protocols, `sftp`, a 3 MB file up and down that compared equal, and (0.10.11) `sudo dpkg -i`
and `-r` of a tweak, typing the password at the prompt. Until 0.10.13 a command run over ssh
(`ssh … id`) often printed its output and then stayed open: sshd waits for its child's end in
`pselect`, with a signal mask that ikernel did not apply. On a RootHide iPhone 14 (0.10.13):
OpenSSH from RootHide's source, a login with a key, commands that ended at once, a terminal, and
`scp` of 3 MB five times each way, compared equal.

## What does not work

See [Known issues](../KNOWN-ISSUES.md#carryseed-on-the-mac). For these tools in short: the Home Screen widgets of
package apps were not looked at, and there is no debugger yet.
