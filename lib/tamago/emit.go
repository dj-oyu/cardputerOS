//go:build tsgo

package main

import (
	"context"
	"runtime"
	"runtime/goos"
	"strings"

	"github.com/microsoft/typescript-go/internal/compiler"
)

func init() { emitSource = emit }

func emit(ctx context.Context, p *compiler.Program, start int64, initial uint64) int32 {
	file := p.SourceFiles()[0]
	if diags := p.GetProgramDiagnostics(); len(diags) != 0 {
		return report(file, diags)
	}
	goos.Yield()
	t := goos.Nanotime()
	var output string
	count := 0
	result := p.Emit(ctx, compiler.EmitOptions{
		WriteFile: func(name, text string, _ *compiler.WriteFileData) error {
			count++
			if strings.HasSuffix(name, ".js") {
				output = text
			} else {
				count = -1
			}
			return nil
		},
	})
	end := goos.Nanotime()
	goos.Yield()
	if result == nil {
		return 2
	}
	if len(result.Diagnostics) != 0 {
		return report(file, result.Diagnostics)
	}
	if result.EmitSkipped || count != 1 {
		println("G7 expected one JavaScript file")
		return 2
	}
	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	println("G7 emit_us", (end-t)/1000, "elapsed_us", (end-start)/1000, "bytes", len(output))
	println("G7 heap", m.HeapAlloc, "allocated", m.TotalAlloc-initial, "gc", m.NumGC)
	goos.PublishJS(output)
	return 0
}
