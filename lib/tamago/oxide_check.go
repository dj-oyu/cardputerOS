//go:build czoxide

package main

import (
	"path"
	"runtime/goos"
	"strings"
	"sync"

	"github.com/microsoft/typescript-go/internal/vfs"
)

type snapshotFS struct {
	vfs.FS
	files    map[string]string
	mu       sync.Mutex
	missing  map[string]bool
	bytes    int
	overflow bool
	editor   bool
}

// esbuild omits type-only imports. Let tsgo resolve declaration files, using
// the same worker mailbox and immutable input manifest as the JS graph.
func (s *snapshotFS) ReadFile(name string) (string, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if text, ok := s.files[name]; ok {
		return text, true
	}
	// Type-only edges can also refer to .ts sources. Never substitute a
	// same-named .ts implementation for the .js we actually bundled.
	allowed := strings.HasSuffix(name, ".ts")
	if s.editor {
		switch path.Ext(name) {
		case ".tsx", ".js", ".jsx", ".mjs", ".cjs":
			allowed = true
		}
	}
	if !(strings.HasPrefix(name, "/sd/") || strings.HasPrefix(name, "/wt/")) || !allowed ||
		strings.ContainsAny(name, "\\\x00") || path.Clean(name) != name ||
		s.missing[name] || s.overflow {
		return "", false
	}
	if _, js := s.files[strings.TrimSuffix(name, ".ts")+".js"]; js {
		return "", false
	}
	text, ok := goos.ReadModule(name)
	if !ok {
		s.missing[name] = true
		return "", false
	}
	s.bytes += len(text)
	if s.bytes > 1<<20 {
		s.overflow = true
		return "", false
	}
	s.files[name] = text
	return text, true
}

func (s *snapshotFS) FileExists(path string) bool {
	_, ok := s.ReadFile(path)
	return ok
}

func (s *snapshotFS) DirectoryExists(path string) bool {
	return path == "/" || path == "/lib" || strings.HasPrefix(path, "/sd") || strings.HasPrefix(path, "/wt")
}
