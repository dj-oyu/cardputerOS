//go:build czoxide

package main

import (
	"errors"
	"path"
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
	files := map[string]string{}
	enabled := goos.WantsCZC()
	sm := api.SourceMapNone
	if enabled {
		sm = api.SourceMapExternal
	}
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
			if !strings.HasPrefix(id, "/sd/") || strings.ContainsAny(id, "\\\x00") {
				return api.OnResolveResult{}, errors.New("unsupported import: " + id)
			}
			if enabled && path.Ext(id) == "" {
				lock.Lock()
				defer lock.Unlock()
				for _, suffix := range []string{".ts", "/index.ts"} {
					name := id + suffix
					if _, found := files[name]; !found {
						src, ok := goos.ReadModule(name)
						if !ok {
							continue
						}
						files[name] = src
					}
					return api.OnResolveResult{Path: name, Namespace: "sd"}, nil
				}
			}
			if loaders[path.Ext(id)] == 0 {
				return api.OnResolveResult{}, errors.New("unsupported import: " + id)
			}
			return api.OnResolveResult{Path: id, Namespace: "sd"}, nil
		})
		b.OnLoad(api.OnLoadOptions{Filter: ".*", Namespace: "sd"}, func(a api.OnLoadArgs) (api.OnLoadResult, error) {
			lock.Lock()
			defer lock.Unlock()
			goos.Yield()
			src := text
			if cached, ok := files[a.Path]; ok {
				src = cached
			} else if a.Path != entry {
				var ok bool
				src, ok = goos.ReadModule(a.Path)
				if !ok {
					return api.OnLoadResult{}, errors.New("cannot read " + a.Path)
				}
			}
			files[a.Path] = src
			count++
			size += len(src)
			return api.OnLoadResult{Contents: &src, Loader: loaders[path.Ext(a.Path)]}, nil
		})
	}}
	result := api.Build(api.BuildOptions{
		AbsWorkingDir: "/sd", EntryPoints: []string{entry}, Plugins: []api.Plugin{sd},
		Bundle: true, Outfile: "/sd/app.js", Sourcemap: sm, SourcesContent: api.SourcesContentExclude, Format: api.FormatESModule, Target: api.ES2022, Platform: api.PlatformNeutral,
		JSXFactory: "UI.createElement", JSXFragment: "UI.Fragment", LogLevel: api.LogLevelSilent,
	})
	goos.Yield()
	if len(result.Errors) != 0 {
		println("esbuild error", result.Errors[0].Text)
		return 1
	}
	var js, sourceMap []byte
	for _, file := range result.OutputFiles {
		if strings.HasSuffix(file.Path, ".map") {
			sourceMap = file.Contents
		} else {
			js = file.Contents
		}
	}
	if len(js) == 0 || len(js) > 1<<20 {
		return 2
	}
	println("build", enabled, "modules", count, "src", size, "js", len(js), "map", len(sourceMap), "bundle_us", (goos.Nanotime()-start)/1000)
	mem("bundle")
	if enabled {
		var ok bool
		js, ok = annotate(entry, files, js, sourceMap)
		if !ok {
			return 3
		}
	}
	println("pipeline_us", (goos.Nanotime()-start)/1000)
	goos.PublishBundle(js)
	return 0
}
