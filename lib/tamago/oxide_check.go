//go:build czoxide

package main

import (
	"github.com/microsoft/typescript-go/internal/vfs"
	"strings"
)

type snapshotFS struct {
	vfs.FS
	files map[string]string
}

func (s snapshotFS) ReadFile(path string) (string, bool) {
	text, ok := s.files[path]
	return text, ok
}

func (s snapshotFS) FileExists(path string) bool {
	_, ok := s.files[path]
	return ok
}

func (s snapshotFS) DirectoryExists(path string) bool {
	return path == "/" || path == "/lib" || strings.HasPrefix(path, "/sd")
}
