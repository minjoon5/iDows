// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
	"sync"

	"golang.org/x/sys/unix"
	"github.com/blacktop/go-plist"
)

// What iDows keeps in a root went by the name of the project it is made from, iDroid, until
// December 2026: files, links, extended attributes and settings. A root of that time gets
// today's names once, before anything looks for them.

// oldNamesMark is a directory every root of that time has. It is renamed last, so that a
// migration cut short begins again.
const oldNamesMark = "System/Library/Caches/idroid"

const oldAttrPrefix, attrPrefix = "user.idroid.", "user.idows."

var newNames = strings.NewReplacer("idroid", "idows", "iDroid", "iDows")

// ownOldName says whether a file's name is one iDows gave, and not one of the user's.
func ownOldName(name string) bool {
	switch name {
	case "idroid", ".idroid", "launchdhook-idroid.dylib", "SystemHook-idroid.dylib",
		"iDroidBrokenPosters", "iDroidAudio.driver", "iDroidAudio":
		return true
	}
	for _, prefix := range []string{"idroid-", ".idroid-", "dev.idroid."} {
		if strings.HasPrefix(name, prefix) {
			return true
		}
	}
	return strings.HasSuffix(name, ".idroid-original")
}

func migrateOldNames(root string) error {
	if st, err := os.Lstat(filepath.Join(root, oldNamesMark)); err != nil || !st.IsDir() {
		return nil
	}
	fmt.Fprintln(os.Stderr, "fwprep: giving this installation's files their new names, once")
	// Our name server of that time asks the kernel by the old names: scripts/boot.sh brings another.
	if err := os.Remove(filepath.Join(root, "usr/libexec/idroid-dns")); err != nil && !errors.Is(err, fs.ErrNotExist) {
		return err
	}
	for _, p := range []string{"System/Library/xpc/launchd.plist", scPrefsRelPath,
		filepath.Join(filepath.Dir(scPrefsRelPath), "NetworkInterfaces.plist")} {
		if err := renameInPlist(filepath.Join(root, p)); err != nil {
			return fmt.Errorf("new names in %s: %w", p, err)
		}
	}

	// The attributes of half a million files, on several threads: names change only after.
	paths := make(chan string, 1024)
	var wg sync.WaitGroup
	var mu sync.Mutex
	var failed error
	for range 8 {
		wg.Go(func() {
			names, value := make([]byte, 64<<10), make([]byte, 64<<10)
			for p := range paths {
				if err := renameAttrs(p, names, value); err != nil {
					mu.Lock()
					failed = errors.Join(failed, fmt.Errorf("%s: %w", p, err))
					mu.Unlock()
				}
			}
		})
	}
	mark := filepath.Join(root, oldNamesMark)
	var renames []string
	walk := filepath.WalkDir(root, func(p string, e fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if e.Type()&fs.ModeSymlink != 0 {
			target, err := os.Readlink(p)
			if err != nil {
				return err
			}
			if to := newLinkTarget(target); to != target {
				tmp := p + ".idows-new"
				_ = os.Remove(tmp)
				if err := os.Symlink(to, tmp); err != nil {
					return err
				}
				if err := os.Rename(tmp, p); err != nil {
					return err
				}
			}
		} else if e.IsDir() || e.Type().IsRegular() {
			paths <- p
		}
		if p != root && p != mark && ownOldName(e.Name()) {
			renames = append(renames, p)
		}
		return nil
	})
	close(paths)
	wg.Wait()
	if err := errors.Join(walk, failed); err != nil {
		return err
	}
	// What is in a directory before the directory.
	for i := len(renames) - 1; i >= 0; i-- {
		if err := renameOld(renames[i]); err != nil {
			return err
		}
	}
	return renameOld(mark)
}

// newLinkTarget is the target with the parts of its path that ownOldName knows renamed.
func newLinkTarget(target string) string {
	parts := strings.Split(target, "/")
	for i, part := range parts {
		if ownOldName(part) {
			parts[i] = newNames.Replace(part)
		}
	}
	return strings.Join(parts, "/")
}

// renameOld renames a file or directory. Where the new name is taken, that is the newer: a
// directory's entries go into it, and an old file goes.
func renameOld(p string) error {
	to := filepath.Join(filepath.Dir(p), newNames.Replace(filepath.Base(p)))
	if _, err := os.Lstat(to); errors.Is(err, fs.ErrNotExist) {
		return os.Rename(p, to)
	} else if err != nil {
		return err
	}
	st, err := os.Lstat(p)
	if err != nil {
		return err
	}
	if st.IsDir() {
		entries, err := os.ReadDir(p)
		if err != nil {
			return err
		}
		for _, e := range entries {
			at := filepath.Join(to, e.Name())
			if _, err := os.Lstat(at); err == nil {
				continue
			}
			if err := os.Rename(filepath.Join(p, e.Name()), at); err != nil {
				return err
			}
		}
	}
	return os.RemoveAll(p)
}

func renameAttrs(p string, names, value []byte) error {
	n, err := unix.Llistxattr(p, names)
	if err == unix.ENOTSUP || err == unix.ENOENT {
		return nil
	} else if err != nil {
		return err
	}
	var st unix.Stat_t
	for name := range strings.SplitSeq(string(names[:n]), "\x00") {
		rest, ours := strings.CutPrefix(name, oldAttrPrefix)
		if !ours {
			continue
		}
		v, err := unix.Lgetxattr(p, name, value)
		if err != nil {
			return err
		}
		set := func() error {
			// (one that is there is of a migration cut short, or newer)
			if err := unix.Lsetxattr(p, attrPrefix+rest, value[:v], unix.XATTR_CREATE); err != nil && err != unix.EEXIST {
				return err
			}
			return unix.Lremovexattr(p, name)
		}
		err = set()
		if err == unix.EACCES && unix.Lstat(p, &st) == nil {
			// The host's user may own a file and not write it.
			if err = unix.Chmod(p, st.Mode&0o7777|0o200); err == nil {
				err = errors.Join(set(), unix.Chmod(p, st.Mode&0o7777))
			}
		}
		if err != nil {
			return err
		}
	}
	return nil
}

func renameInPlist(path string) error {
	raw, err := os.ReadFile(path)
	if errors.Is(err, fs.ErrNotExist) {
		return nil
	} else if err != nil {
		return err
	}
	var doc any
	format, err := plist.Unmarshal(raw, &doc)
	if err != nil {
		return nil // (what cannot be read is for those who read it to report)
	}
	changed := false
	var walk func(v any) any
	walk = func(v any) any {
		switch v := v.(type) {
		case string:
			to := newNames.Replace(v)
			changed = changed || to != v
			return to
		case []any:
			for i := range v {
				v[i] = walk(v[i])
			}
		case map[string]any:
			for key, value := range v {
				value = walk(value)
				if to := walk(key).(string); to != key {
					delete(v, key)
					key = to
				}
				v[key] = value
			}
		}
		return v
	}
	doc = walk(doc)
	if !changed {
		return nil
	}
	out, err := plist.Marshal(doc, format)
	if err != nil {
		return err
	}
	st, err := os.Stat(path)
	if err != nil {
		return err
	}
	attrs := map[string][]byte{}
	for _, name := range []string{"owner", "mode", "flags", "crtime", "docid"} {
		var value [64]byte
		if n, err := unix.Getxattr(path, oldAttrPrefix+name, value[:]); err == nil {
			attrs[attrPrefix+name] = value[:n]
		}
	}
	return writeFileAtomicWithXattrs(path, out, st.Mode().Perm(), attrs)
}
