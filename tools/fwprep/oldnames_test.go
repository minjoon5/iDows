// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"testing"

	"golang.org/x/sys/unix"
	"github.com/blacktop/go-plist"
)

func TestMigrateOldNames(t *testing.T) {
	root := t.TempDir()
	at := func(p string) string { return filepath.Join(root, p) }
	write := func(p, s string, mode os.FileMode) {
		t.Helper()
		if err := os.MkdirAll(filepath.Dir(at(p)), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(at(p), []byte(s), mode); err != nil {
			t.Fatal(err)
		}
	}
	write(oldNamesMark+"/identity", "machine", 0o644)
	write("private/var/db/idroid/device-identity", "id", 0o600)
	write("usr/libexec/idroid-dns", "old", 0o755)
	write("usr/libexec/idows-dns", "new", 0o755)
	write("cache/idroid-tsd-180000000", "tsd", 0o644)
	write("private/var/mobile/my idroid notes.txt", "the user's", 0o644)
	write("c/Blobs/.idroid/12", "blob", 0o644)
	if err := os.Symlink(".idroid/12", at("c/Blobs/a")); err != nil {
		t.Fatal(err)
	}
	if err := unix.Setxattr(at("cache"), "user.idroid.owner", []byte("12345678"), 0); err != nil {
		t.Skip("no extended attributes here:", err)
	}
	if err := unix.Setxattr(at("c/Blobs/.idroid/12"), "user.idroid.bloblinks", []byte{1, 0, 0, 0}, 0); err != nil {
		t.Fatal(err)
	}
	if err := unix.Setxattr(at("cache"), "user.other", []byte("x"), 0); err != nil {
		t.Fatal(err)
	}
	prefs, _ := plist.Marshal(map[string]any{"NetworkServices": map[string]any{"dev.idroid.en0": map[string]any{"n": 1}},
		"ServiceOrder": []any{"dev.idroid.en0", "other"}}, plist.BinaryFormat)
	write(scPrefsRelPath, string(prefs), 0o600)
	if err := unix.Setxattr(at(scPrefsRelPath), "user.idroid.mode", []byte{0xa4, 1}, 0); err != nil {
		t.Fatal(err)
	}
	for range 2 { // (the second time there is nothing to do)
		if err := migrateOldNames(root); err != nil {
			t.Fatal(err)
		}
	}
	for p, want := range map[string]string{
		"System/Library/Caches/idows/identity": "machine", "private/var/db/idows/device-identity": "id",
		"usr/libexec/idows-dns": "new", "cache/idows-tsd-180000000": "tsd",
		"private/var/mobile/my idroid notes.txt": "the user's", "c/Blobs/a": "blob"} {
		if b, err := os.ReadFile(at(p)); err != nil || string(b) != want {
			t.Errorf("%s: %q, %v", p, b, err)
		}
	}
	for _, p := range []string{oldNamesMark, "usr/libexec/idroid-dns", "private/var/db/idroid"} {
		if _, err := os.Lstat(at(p)); !os.IsNotExist(err) {
			t.Errorf("%s is still there", p)
		}
	}
	for _, a := range [][3]string{{"cache", "user.idows.owner", "12345678"}, {"cache", "user.other", "x"},
		{"c/Blobs/.idows/12", "user.idows.bloblinks", "\x01\x00\x00\x00"}, {scPrefsRelPath, "user.idows.mode", "\xa4\x01"}} {
		var v [16]byte
		if n, err := unix.Getxattr(at(a[0]), a[1], v[:]); err != nil || string(v[:n]) != a[2] {
			t.Errorf("%s of %s: %q, %v", a[1], a[0], v[:max(n, 0)], err)
		}
	}
	if _, err := unix.Getxattr(at("cache"), "user.idroid.owner", nil); err != unix.ENODATA {
		t.Error("the old attribute is still there:", err)
	}
	var doc map[string]any
	b, _ := os.ReadFile(at(scPrefsRelPath))
	if _, err := plist.Unmarshal(b, &doc); err != nil {
		t.Fatal(err)
	}
	if doc["NetworkServices"].(map[string]any)["dev.idows.en0"] == nil || doc["ServiceOrder"].([]any)[0] != "dev.idows.en0" {
		t.Error("settings:", doc)
	}
}
