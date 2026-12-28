package main

import (
	"runtime"
	"runtime/goos"
	"time"
)

// The optional parser is linked only in the G4 payload.
var parse func(string, string) int32

func main() {
	goos.MainEntered()
	if parse != nil {
		if name, text := goos.Source(); name != "" {
			goos.Exit(parse(name, text))
			return
		}
	}
	println("G2 hello from TamaGo", runtime.Version(), runtime.GOMAXPROCS(0))
	if runtime.GOMAXPROCS(0) != 1 {
		panic("expected one P")
	}
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	work := goos.Nanotime()
	ch := make(chan []byte)
	go func() {
		defer close(ch)
		for i := 0; i < 2048; i++ {
			p := make([]byte, 8192)
			p[0], p[8191] = byte(i), byte(i>>8)
			ch <- p
			if i%64 == 0 {
				goos.Yield()
			}
		}
	}()
	n := 0
	for p := range ch {
		if int(p[0])+256*int(p[8191]) != n {
			panic("channel order")
		}
		n++
	}
	drained := goos.Nanotime()
	runtime.GC()
	collected := goos.Nanotime()
	runtime.ReadMemStats(&after)
	println("G3 messages", n, "gc", after.NumGC-before.NumGC, "allocated", after.TotalAlloc-before.TotalAlloc, "live", after.HeapAlloc)
	if n != 2048 || after.NumGC <= before.NumGC || after.HeapAlloc > before.HeapAlloc+1<<20 {
		panic("gc")
	}
	start := time.Now()
	time.Sleep(20 * time.Millisecond)
	slept := time.Since(start)
	if slept < 20*time.Millisecond {
		panic("clock")
	}
	println("G3 timer ok")
	println("Go_us work", (drained-work)/1000, "forced_gc", (collected-drained)/1000,
		"sleep", slept.Microseconds(), "pause_total", (after.PauseTotalNs-before.PauseTotalNs)/1000)
	println("Go_bytes initial", before.HeapAlloc, "heap_sys", after.HeapSys, "sys", after.Sys,
		"stack", after.StackInuse, "forced_cycles", after.NumForcedGC-before.NumForcedGC)
}
