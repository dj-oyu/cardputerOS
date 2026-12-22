//go:build tamago && arm64 && czesbuild

package goos

import "unsafe"

// Keep the output alive until EXITED, without copying the entire bundle.
var bundle []byte

func PublishBundle(data []byte) {
	bundle = data
	invoke(8, uintptr(unsafe.Pointer(unsafe.SliceData(bundle))))
	invoke(9, uintptr(len(bundle)))
}

// The caller serializes loads. Core 0 fills this buffer only while parked.
var module struct {
	Name [512]byte
	Data [128 * 1024]byte
}

func ReadModule(path string) (string, bool) {
	if len(path) >= len(module.Name) {
		return "", false
	}
	module.Name[copy(module.Name[:], path)] = 0
	n := invoke(10, uintptr(unsafe.Pointer(&module)))
	if n == 0 {
		return "", false
	}
	return string(module.Data[:n-1]), true
}
