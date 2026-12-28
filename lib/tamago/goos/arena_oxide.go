//go:build tamago && arm64 && tscheck && czoxide

package goos

import "unsafe"

// The full Node SDK, Hono and generated JS AST coexist during hint mapping.
const arenaMiB = 128

func WantsCZC() bool { return invoke(11, 0) != 0 }

// The editor holds these immutable strings until the worker exits.
func EditorQuery() (string, int, string) {
	if invoke(12, 0) == 0 {
		return "", 0, ""
	}
	kind := unsafe.String((*byte)(unsafe.Pointer(invoke(12, 1))), int(invoke(12, 2)))
	query := unsafe.String((*byte)(unsafe.Pointer(invoke(12, 3))), int(invoke(12, 4)))
	return kind, int(invoke(12, 5)), query
}
