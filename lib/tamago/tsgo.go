//go:build tsgo

package main

import (
	"runtime"
	"runtime/goos"
	"strconv"
	"unicode/utf8"

	"github.com/microsoft/typescript-go/internal/ast"
	"github.com/microsoft/typescript-go/internal/binder"
	"github.com/microsoft/typescript-go/internal/core"
	"github.com/microsoft/typescript-go/internal/locale"
	"github.com/microsoft/typescript-go/internal/parser"
	"github.com/microsoft/typescript-go/internal/scanner"
	"github.com/microsoft/typescript-go/internal/tspath"
)

var checkSource func(string, string, uintptr) int32

func init() { parse = parseSource }

func parseSource(path, text string) int32 {
	if !utf8.ValidString(text) {
		println("G4 invalid UTF-8")
		return 2
	}
	if mode := goos.CheckMode(); mode != 0 && checkSource != nil {
		return checkSource(path, text, mode)
	}
	opts := ast.SourceFileParseOptions{FileName: path, Path: tspath.Path(path)}
	kind := core.GetScriptKindFromFileName(path)
	var before, after runtime.MemStats
	runtime.ReadMemStats(&before)
	goos.Yield()
	start := goos.Nanotime()
	file := parser.ParseSourceFile(opts, text, kind)
	us := (goos.Nanotime() - start) / 1000
	goos.Yield()
	runtime.ReadMemStats(&after)
	diags := file.Diagnostics()
	println("G4 bytes", len(text), "statements", len(file.Statements.Nodes), "nodes", file.NodeCount, "errors", len(diags))
	println("G4 parse_us", us, "allocated", after.TotalAlloc-before.TotalAlloc, "heap", after.HeapAlloc, "sys", after.Sys, "gc", after.NumGC-before.NumGC)
	println("G4 initial_heap", before.HeapAlloc, "stack", after.StackInuse, "pause_us", (after.PauseTotalNs-before.PauseTotalNs)/1000)
	if len(diags) == 0 && goos.BindRequested() {
		before = after
		start = goos.Nanotime()
		binder.BindSourceFile(file)
		us = (goos.Nanotime() - start) / 1000
		goos.Yield()
		runtime.ReadMemStats(&after)
		diags = file.BindDiagnostics()
		println("G5 symbols", file.SymbolCount, "errors", len(diags))
		println("G5 bind_us", us, "allocated", after.TotalAlloc-before.TotalAlloc, "heap", after.HeapAlloc, "gc", after.NumGC-before.NumGC)
	}
	return report(file, diags)
}

func report(file *ast.SourceFile, diags []*ast.Diagnostic) int32 {
	for i, d := range diags {
		if i == 3 {
			break
		}
		if d.File() == nil || d.Pos() < 0 {
			println("TS"+strconv.Itoa(int(d.Code())), d.Localize(locale.Default))
			continue
		}
		line, col := scanner.GetECMALineAndUTF16CharacterOfPosition(file, d.Pos())
		println("TS"+strconv.Itoa(int(d.Code())), strconv.Itoa(line+1)+":"+strconv.Itoa(int(col)+1), "byte", d.Pos(), "length", d.Len(), d.Localize(locale.Default))
	}
	if len(diags) > 0 {
		return 1
	}
	return 0
}
