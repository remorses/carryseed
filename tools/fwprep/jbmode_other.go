// SPDX-License-Identifier: GPL-3.0-or-later

//go:build !linux

package main

// Only ikernel's hosts (Linux and Android) keep guest modes; elsewhere (tests on a Mac) the
// host's mode is all there is.
func jbSetModeAttr(p string, perms uint32) error { return nil }
func jbRemoveModeAttr(p string)                  {}
func jbHasModeAttr(p string) bool                { return false }
