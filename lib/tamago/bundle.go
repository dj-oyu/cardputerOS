//go:build czesbuild

package main

import (
	"errors"
	"path"
	"runtime"
	"runtime/goos"
	"strings"
	"sync"

	"github.com/evanw/esbuild/pkg/api"
)

func init() { parse = bundle }

func bundle(entry, text string) int32 {
	start := goos.Nanotime()
	var lock sync.Mutex
	count, size := 0, 0
	loaders := map[string]api.Loader{
		".js": api.LoaderJS, ".jsx": api.LoaderJSX,
		".ts": api.LoaderTS, ".tsx": api.LoaderTSX,
	}
	sd := api.Plugin{Name: "sd", Setup: func(b api.PluginBuild) {
		b.OnResolve(api.OnResolveOptions{Filter: ".*"}, func(a api.OnResolveArgs) (api.OnResolveResult, error) {
			id := a.Path
			if strings.HasPrefix(id, "node:") {
				return api.OnResolveResult{Path: id, External: true}, nil
			}
			if strings.HasPrefix(id, "./") || strings.HasPrefix(id, "../") {
				id = path.Join(path.Dir(a.Importer), id)
			} else if !strings.HasPrefix(id, "/sd/") {
				return api.OnResolveResult{}, errors.New("unsupported import: " + id)
			}
			id = path.Clean(id)
			if !strings.HasPrefix(id, "/sd/") || strings.ContainsAny(id, "\\\x00") || loaders[path.Ext(id)] == 0 {
				return api.OnResolveResult{}, errors.New("unsupported import: " + id)
			}
			return api.OnResolveResult{Path: id, Namespace: "sd"}, nil
		})
		b.OnLoad(api.OnLoadOptions{Filter: ".*", Namespace: "sd"}, func(a api.OnLoadArgs) (api.OnLoadResult, error) {
			lock.Lock()
			defer lock.Unlock()
			goos.Yield()
			src := text
			if a.Path != entry {
				var ok bool
				src, ok = goos.ReadModule(a.Path)
				if !ok {
					return api.OnLoadResult{}, errors.New("cannot read " + a.Path)
				}
			}
			count++
			size += len(src)
			return api.OnLoadResult{Contents: &src, Loader: loaders[path.Ext(a.Path)]}, nil
		})
	}}
	result := api.Build(api.BuildOptions{
		AbsWorkingDir: "/sd", EntryPoints: []string{entry}, Plugins: []api.Plugin{sd},
		Bundle: true, Format: api.FormatESModule, Target: api.ES2022, Platform: api.PlatformNeutral,
		JSXFactory: "UI.createElement", JSXFragment: "UI.Fragment", LogLevel: api.LogLevelSilent,
	})
	goos.Yield()
	if len(result.Errors) != 0 {
		println("esbuild error", result.Errors[0].Text)
		return 1
	}
	if len(result.OutputFiles) != 1 || len(result.OutputFiles[0].Contents) > 1<<20 {
		println("expected a single JS output up to 1 MiB")
		return 1
	}
	js := result.OutputFiles[0].Contents
	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	println("esbuild modules", count, "input", size, "output", len(js), "elapsed_us", (goos.Nanotime()-start)/1000)
	println("esbuild heap", m.HeapAlloc, "sys", m.Sys, "gc", m.NumGC)
	goos.PublishBundle(js)
	return 0
}
