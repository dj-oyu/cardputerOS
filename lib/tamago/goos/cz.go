//go:build tamago && arm64

// Package goos supplies the TamaGo runtime hooks for the CardputerOS probe.
package goos

import "unsafe"

const (
	ArenaBaseOffset     = 0
	HeapAddrBits        = 40
	LogHeapArenaBytes   = 22
	LogPallocChunkPages = 9
	MinPhysPageSize     = 4096
	StackSystem         = 0
)

var (
	RamStart       uint = 0x11E00000 // tools/tamago.py reads it: near the upper end of the kernel's heap, which fills from below
	RamSize        uint = arenaMiB << 20
	RamStackOffset uint
	Bloc, BlocMax  uintptr
	Exit           = exit
	Idle           = idle
	ProcID         func() uint64
	Task           func(sp, mp, gp, fn unsafe.Pointer)
	Wake           func(uint64)
)

func CPUInit()
func invoke(op, arg uintptr) uintptr

//go:nosplit
func Hwinit0() {}

//go:nosplit
func InitRNG() {}

//go:nosplit
func Hwinit1() {}

//go:nosplit
func Nanotime() int64 { return int64(invoke(0, 0)) }

//go:nosplit
func Printk(c byte) { invoke(1, uintptr(c)) }

// Stamp main entry on the same clock as the worker launch.
func MainEntered() { invoke(7, 0) }

//go:nosplit
func GetRandomData(b []byte) {
	for i := range b {
		v := invoke(2, 0)
		if v > 255 {
			exit(130)
		}
		b[i] = byte(v)
	}
}

func idle(until int64) {
	// This single-threaded test only has timed wakeups. Fail closed on
	// a deadlock instead of spinning in the scheduler with no event source.
	if rc := invoke(3, uintptr(until)); rc == 130 {
		exit(130)
	} else if rc != 0 {
		exit(2)
	}
}

func exit(code int32) { invoke(4, uintptr(code)) }

// Source borrows an immutable snapshot until the worker exits.
func Source() (string, string) {
	if invoke(6, 0) == 0 {
		return "", ""
	}
	path := unsafe.String((*byte)(unsafe.Pointer(invoke(6, 1))), int(invoke(6, 2)))
	text := unsafe.String((*byte)(unsafe.Pointer(invoke(6, 3))), int(invoke(6, 4)))
	return path, text
}

// BindRequested selects declaration binding for the current source snapshot.
func BindRequested() bool { return invoke(6, 5) != 0 }

func CheckMode() uintptr { return invoke(6, 6) }

// Retain the emitter's immutable backing store until the whole VM exits.
// Core 0 reads it only after EXITED and before freeing the arena.
var emitted string

func PublishJS(text string) {
	emitted = text
	invoke(8, uintptr(unsafe.Pointer(unsafe.StringData(emitted))))
	invoke(9, uintptr(len(emitted)))
}

func Yield() {
	if invoke(5, 0) != 0 {
		exit(130)
	}
}
