// SPDX-License-Identifier: GPL-3.0-or-later

package main

import "syscall"

// ikernel keeps a guest mode the host file cannot hold in this xattr (kernel/darwin.cpp,
// set_guest_mode): two bytes, little-endian, the mode's low 12 bits.
const jbModeAttr = "user.idroid.mode"

func jbSetModeAttr(p string, perms uint32) error {
	return syscall.Setxattr(p, jbModeAttr, []byte{byte(perms), byte(perms >> 8)}, 0)
}

func jbRemoveModeAttr(p string) {
	syscall.Removexattr(p, jbModeAttr)
}

func jbHasModeAttr(p string) bool {
	n, err := syscall.Getxattr(p, jbModeAttr, make([]byte, 2))
	return err == nil && n == 2
}
