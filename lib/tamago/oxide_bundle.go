//go:build czoxide

package main

import (
	"encoding/json"
	"errors"
	"path"
	"runtime/goos"
	"strconv"
	"strings"
	"sync"

	"github.com/evanw/esbuild/pkg/api"
	"github.com/microsoft/typescript-go/internal/bundled/libs"
)

// Set by the standalone shell build. ES modules remain the normal SDK output.
var shellBundle string

func init() { parse = bundle }

func bundle(entry, text string) int32 {
	if shellBundle == "1" {
		if kind, pos, query := goos.EditorQuery(); kind != "" {
			return editorQuery(entry, text, kind, pos, query)
		}
	}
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
	if shellBundle == "1" {
		loaders[".mjs"], loaders[".cjs"] = api.LoaderJS, api.LoaderJS
	}
	if shellBundle == "1" {
		valid := func(name string) bool {
			return (strings.HasPrefix(name, "/sd/") || strings.HasPrefix(name, "/wt/")) && path.Clean(name) == name && !strings.ContainsAny(name, "\\\x00")
		}
		stats := map[string]int{}
		goos.PackageStat = func(name string) int {
			if name == "/" || name == "/sd" {
				return 2
			}
			if !valid(name) {
				return 0
			}
			lock.Lock()
			defer lock.Unlock()
			if v, ok := stats[name]; ok {
				return v
			}
			v := goos.StatModule(name)
			stats[name] = v
			return v
		}
		goos.PackageRead = func(name string) (string, bool) {
			if !valid(name) {
				return "", false
			}
			lock.Lock()
			defer lock.Unlock()
			if src, ok := files[name]; ok {
				return src, true
			}
			src, ok := goos.ReadModule(name)
			if ok {
				files[name] = src
			}
			return src, ok
		}
		defer func() { goos.PackageStat = nil; goos.PackageRead = nil }()
	}
	sd := api.Plugin{Name: "sd", Setup: func(b api.PluginBuild) {
		b.OnResolve(api.OnResolveOptions{Filter: ".*"}, func(a api.OnResolveArgs) (api.OnResolveResult, error) {
			if a.PluginData == "package" {
				return api.OnResolveResult{}, nil
			}
			id := a.Path
			if shellBundle == "1" {
				if id == "/sd/.oxide-web" && a.Importer == "" {
					return api.OnResolveResult{Path: "./fetch.js", Namespace: "builtin", SideEffects: api.SideEffectsFalse}, nil
				}
				spec := strings.TrimPrefix(id, "node:")
				if spec == "path/posix" {
					spec = "path"
				}
				if _, ok := libs.Builtins[spec]; ok && (!strings.HasPrefix(spec, ".") || a.Namespace == "builtin") {
					return api.OnResolveResult{Path: spec, Namespace: "builtin"}, nil
				}
				if !strings.HasPrefix(id, "node:") && !strings.HasPrefix(id, "/") &&
					!strings.HasPrefix(id, "./") && !strings.HasPrefix(id, "../") {
					resolved := b.Resolve(id, api.ResolveOptions{Importer: a.Importer, Namespace: "file", Kind: a.Kind, ResolveDir: path.Dir(a.Importer), PluginData: "package"})
					if len(resolved.Errors) > 0 {
						return api.OnResolveResult{Errors: resolved.Errors}, nil
					}
					id = resolved.Path
				}
				if strings.HasPrefix(id, "node:") {
					return api.OnResolveResult{}, errors.New("unsupported builtin: " + id)
				}
			}
			if strings.HasPrefix(id, "node:") {
				return api.OnResolveResult{Path: id, External: true}, nil
			}
			if strings.HasPrefix(id, "./") || strings.HasPrefix(id, "../") {
				id = path.Join(path.Dir(a.Importer), id)
			} else if !(strings.HasPrefix(id, "/sd/") || strings.HasPrefix(id, "/wt/")) {
				return api.OnResolveResult{}, errors.New("unsupported import: " + id)
			}
			id = path.Clean(id)
			if !(strings.HasPrefix(id, "/sd/") || strings.HasPrefix(id, "/wt/")) || strings.ContainsAny(id, "\\\x00") {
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
			if strings.HasPrefix(entry, "/wt/") && id != entry && path.Ext(id) == ".js" && goos.StatModule(id) == 0 {
				// TS projects retain .js import specifiers in their sources.
				for _, suffix := range []string{".ts", ".tsx"} {
					candidate := strings.TrimSuffix(id, ".js") + suffix
					if goos.StatModule(candidate) == 1 {
						id = candidate
						break
					}
				}
			}
			if shellBundle == "1" && id != entry {
				// Keep CommonJS execution, cycles and singleton identity in
				// node:module, including the require() side of dual packages.
				cjs := path.Ext(id) == ".cjs"
				if path.Ext(id) == ".js" && strings.Contains(id, "/node_modules/") {
					cjs = true
					for dir := path.Dir(id); dir != "/" && dir != "/wt" && dir != "/sd" && path.Base(dir) != "node_modules"; dir = path.Dir(dir) {
						if raw, ok := goos.PackageRead(path.Join(dir, "package.json")); ok {
							var pkg struct{ Type string }
							if err := json.Unmarshal([]byte(raw), &pkg); err != nil {
								return api.OnResolveResult{}, err
							}
							cjs = pkg.Type != "module"
							break
						}
					}
				}
				if cjs {
					return api.OnResolveResult{Path: id, Namespace: "commonjs"}, nil
				}
			}
			if loaders[path.Ext(id)] == 0 {
				return api.OnResolveResult{}, errors.New("unsupported import: " + id)
			}
			return api.OnResolveResult{Path: id, Namespace: "sd"}, nil
		})
		b.OnLoad(api.OnLoadOptions{Filter: ".*", Namespace: "commonjs"}, func(a api.OnLoadArgs) (api.OnLoadResult, error) {
			src := "import {loadCommonJS} from 'node:module'; export default loadCommonJS(" + strconv.Quote(a.Path) + ",false)"
			return api.OnLoadResult{Contents: &src, Loader: api.LoaderJS}, nil
		})
		b.OnLoad(api.OnLoadOptions{Filter: ".*", Namespace: "builtin"}, func(a api.OnLoadArgs) (api.OnLoadResult, error) {
			src := libs.Builtins[a.Path]
			return api.OnLoadResult{Contents: &src, Loader: api.LoaderJS}, nil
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
	options := api.BuildOptions{
		AbsWorkingDir: "/sd", EntryPoints: []string{entry}, Plugins: []api.Plugin{sd},
		Bundle: true, Outfile: "/sd/app.js", Sourcemap: sm, SourcesContent: api.SourcesContentExclude,
		Format: api.FormatESModule, Target: api.ES2022, Platform: api.PlatformNeutral,
		JSXFactory: "UI.createElement", JSXFragment: "UI.Fragment", LogLevel: api.LogLevelSilent,
	}
	if shellBundle == "1" {
		// Let esbuild order the whole graph, including async dependencies.
		// An export-free synthetic root leaves one script completion Promise.
		// Banner/footer keep the original source map and CZC offsets aligned.
		options.MainFields = []string{"main"}
		options.Conditions = []string{"node"}
		options.Inject = []string{"/sd/.oxide-web"}
		options.EntryPoints = nil
		options.Stdin = &api.StdinOptions{
			Contents:   "import * as entry from " + strconv.Quote(entry) + "; globalThis.__czExports = entry;",
			Sourcefile: "oxide-entry.js", ResolveDir: "/sd", Loader: api.LoaderJS,
		}
		options.Supported = map[string]bool{"import-meta": false}
		options.Banner = map[string]string{"js": "(async () => {\"use strict\"; let __czNamespaces;"}
		options.Footer = map[string]string{"js": "})();"}
	}
	result := api.Build(options)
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
