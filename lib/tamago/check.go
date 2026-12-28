//go:build tsgo

package main

import (
	"context"
	"embed"
	"runtime"
	"runtime/goos"

	"github.com/microsoft/typescript-go/internal/bundled/libs"
	"github.com/microsoft/typescript-go/internal/compiler"
	"github.com/microsoft/typescript-go/internal/core"
	"github.com/microsoft/typescript-go/internal/tsoptions"
	"github.com/microsoft/typescript-go/internal/tspath"
	"github.com/microsoft/typescript-go/internal/vfs"
	"github.com/microsoft/typescript-go/internal/vfs/iovfs"
)

func init() { checkSource = check }

// Only the borrowed source and selected declarations exist on this worker.
// Delegate other operations to an empty read-only file system.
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
	return path == "/" || path == "/lib" || path == "/sd"
}

var emitSource func(context.Context, *compiler.Program, int64, uint64) int32

func check(path, text string, mode uintptr) int32 {
	ctx := context.Background()
	var before, parsed, bound, after runtime.MemStats
	runtime.ReadMemStats(&before)
	goos.Yield()
	start := goos.Nanotime()
	fs := snapshotFS{iovfs.From(embed.FS{}, true), map[string]string{path: text}}
	opts := &core.CompilerOptions{NoEmit: core.TSTrue, Strict: core.TSTrue, SkipLibCheck: core.TSTrue, NoLib: core.TSTrue}
	library := mode == 2
	if mode == 3 {
		if emitSource == nil {
			return 2
		}
		// Match transpile.TranspileModule, sharing the borrowed G6 source
		// and single-threaded host instead of constructing a second VFS.
		opts.NoEmit = core.TSFalse
		opts.NoCheck, opts.NoResolve, opts.IsolatedModules = core.TSTrue, core.TSTrue, core.TSTrue
		opts.Target, opts.Module = core.ScriptTargetES2022, core.ModuleKindESNext
		opts.ModuleResolution = core.ModuleResolutionKindBundler
		opts.NewLine = core.NewLineKindLF
		opts.Jsx, opts.JsxFactory, opts.JsxFragmentFactory = core.JsxEmitReact, "UI.createElement", "UI.Fragment"
	}
	if library {
		fs.files["/lib/lib.es5.d.ts"] = libs.ES5
		fs.files["/lib/lib.decorators.d.ts"] = libs.Decorators
		fs.files["/lib/lib.decorators.legacy.d.ts"] = libs.Legacy
		opts.NoLib = core.TSFalse
		opts.Lib = []string{"lib.es5.d.ts"}
	}
	cfg := tsoptions.NewParsedCommandLine(opts, []string{path}, tspath.ComparePathsOptions{CurrentDirectory: "/", UseCaseSensitiveFileNames: true})
	p := compiler.NewProgram(compiler.ProgramOptions{
		Config: cfg, Host: compiler.NewCompilerHost("/", fs, "/lib", nil, nil, nil), SingleThreaded: core.TSTrue,
	})
	file := p.GetSourceFile(path)
	if file == nil || len(p.SourceFiles()) != len(fs.files) {
		println("G6 unexpected files", len(p.SourceFiles()))
		return 2
	}
	if diags := p.GetSyntacticDiagnostics(ctx, file); len(diags) != 0 {
		return report(file, diags)
	}
	if mode == 3 {
		return emitSource(ctx, p, start, before.TotalAlloc)
	}
	t1 := goos.Nanotime()
	runtime.ReadMemStats(&parsed)
	goos.Yield()
	t2 := goos.Nanotime()
	p.BindSourceFiles()
	t3 := goos.Nanotime()
	runtime.ReadMemStats(&bound)
	goos.Yield()
	t4 := goos.Nanotime()
	diags := p.GetSemanticDiagnostics(ctx, file)
	globals := p.GetGlobalDiagnostics(ctx)
	end := goos.Nanotime()
	runtime.ReadMemStats(&after)
	runtime.KeepAlive(p)
	goos.Yield()
	println("G6 files", len(p.SourceFiles()), "errors", len(diags), "globals", len(globals))
	println("G6 parse_us", (t1-start)/1000, "bind_us", (t3-t2)/1000, "check_us", (end-t4)/1000, "elapsed_us", (end-start)/1000)
	println("G6 heap", before.HeapAlloc, parsed.HeapAlloc, bound.HeapAlloc, after.HeapAlloc, "sys", after.Sys, "allocated", after.TotalAlloc-before.TotalAlloc, "gc", after.NumGC-before.NumGC)
	if library && len(globals) != 0 {
		return 2
	}
	return report(file, diags)
}
