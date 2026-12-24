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

// esbuild's resolver uses the same serialized mailbox as OnLoad.
// The SD backend is installed for the duration of one shell bundle.
var PackageStat func(string) int
var PackageRead func(string) (string, bool)

func StatModule(name string) int {
	if len(name)+1 >= len(module.Name) { return 0 }
	module.Name[0] = '?'
	module.Name[1+copy(module.Name[1:], name)] = 0
	return int(invoke(10, uintptr(unsafe.Pointer(&module))))
}
