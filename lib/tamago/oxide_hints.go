//go:build czoxide

package main

import (
	"context"
	"crypto/sha256"
	"embed"
	"encoding/binary"
	"encoding/json"
	"github.com/evanw/esbuild/pkg/api"
	"runtime"
	"runtime/goos"
	"sort"
	"strconv"
	"strings"
	"unicode/utf8"

	"github.com/microsoft/typescript-go/internal/ast"
	"github.com/microsoft/typescript-go/internal/astnav"
	"github.com/microsoft/typescript-go/internal/bundled/libs"
	"github.com/microsoft/typescript-go/internal/compiler"
	"github.com/microsoft/typescript-go/internal/core"
	"github.com/microsoft/typescript-go/internal/tsoptions"
	"github.com/microsoft/typescript-go/internal/tspath"
	"github.com/microsoft/typescript-go/internal/vfs/iovfs"
)

func mem(phase string) {
	var m runtime.MemStats
	runtime.ReadMemStats(&m)
	println(phase, "heap", m.HeapAlloc, "sys", m.Sys, "allocated", m.TotalAlloc, "gc", m.NumGC)
}

type sourceMap struct {
	Sources  []string
	Mappings string
}
type point struct{ line, col int }

// Both axes of a Source Map use zero-based UTF-16 columns. Only exact
// token starts in the entry module qualify. Never borrow the previous span.
func decode(data []byte, entry string) (map[point]point, bool) {
	var sm sourceMap
	if json.Unmarshal(data, &sm) != nil {
		return nil, false
	}
	loc := map[point]point{}
	file, line, col := 0, 0, 0
	for row, raw := range strings.Split(sm.Mappings, ";") {
		gen := 0
		for _, seg := range strings.Split(raw, ",") {
			if seg == "" {
				continue
			}
			var f [5]int
			n, shift, v := 0, 0, 0
			for _, b := range []byte(seg) {
				digit := strings.IndexByte("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", b)
				if digit < 0 || n == len(f) || shift > 30 {
					return nil, false
				}
				v |= (digit & 31) << shift
				if digit&32 != 0 {
					shift += 5
					continue
				}
				f[n] = v >> 1
				if v&1 != 0 {
					f[n] = -f[n]
				}
				n++
				v = 0
				shift = 0
			}
			if shift != 0 || (n != 1 && n != 4 && n != 5) {
				return nil, false
			}
			gen += f[0]
			if n == 1 {
				continue
			}
			file += f[1]
			line += f[2]
			col += f[3]
			if file < 0 || file >= len(sm.Sources) {
				return nil, false
			}
			if strings.TrimPrefix(sm.Sources[file], "sd:") == entry {
				loc[point{row, gen}] = point{line, col}
			}
		}
	}
	return loc, true
}
func offset(line string, col int) int {
	for i, r := range line {
		if col == 0 {
			return i
		}
		col--
		if r > 65535 {
			col--
		}
	}
	if col == 0 {
		return len(line)
	}
	return -1
}
func annotate(entry string, files map[string]string, js, data []byte) ([]byte, bool) {
	start := goos.Nanotime()
	mapping, ok := decode(data, entry)
	if !ok || len(mapping) == 0 {
		println("invalid map", len(mapping), string(data[:min(140, len(data))]))
		return nil, false
	}
	ctx := context.Background()
	files["/lib/lib.es5.d.ts"] = libs.ES5
	files["/lib/lib.decorators.d.ts"] = libs.Decorators
	files["/lib/lib.decorators.legacy.d.ts"] = libs.Legacy
	fs := snapshotFS{iovfs.From(embed.FS{}, true), files}
	opts := &core.CompilerOptions{NoEmit: core.TSTrue, Strict: core.TSTrue, AllowJs: core.TSTrue, SkipLibCheck: core.TSTrue, Target: core.ScriptTargetES2022, Module: core.ModuleKindESNext, ModuleResolution: core.ModuleResolutionKindBundler, Lib: []string{"lib.es5.d.ts"}}
	roots := []string{entry}
	opts.AllowImportingTsExtensions = core.TSTrue
	if strings.HasSuffix(entry, ".tsx") || strings.HasSuffix(entry, ".jsx") {
		opts.Jsx = core.JsxEmitReact
		opts.JsxFactory = "UI.createElement"
		opts.JsxFragmentFactory = "UI.Fragment"
		files["/lib/cardputer.d.ts"] = libs.CardputerUI
		roots = append(roots, "/lib/cardputer.d.ts")
	}
	cfg := tsoptions.NewParsedCommandLine(opts, roots, tspath.ComparePathsOptions{CurrentDirectory: "/", UseCaseSensitiveFileNames: true})
	p := compiler.NewProgram(compiler.ProgramOptions{Config: cfg, Host: compiler.NewCompilerHost("/", fs, "/lib", nil, nil, nil), SingleThreaded: core.TSTrue})
	file := p.GetSourceFile(entry)
	if file == nil {
		return nil, false
	}
	diag := p.GetSemanticDiagnostics(ctx, file)
	println("program", len(p.SourceFiles()), "diagnostics", len(diag), "globals", len(p.GetGlobalDiagnostics(ctx)), "mapped", len(mapping))
	reportDiagnostics(file, diag, true)
	if len(diag) != 0 || len(p.GetGlobalDiagnostics(ctx)) != 0 {
		return nil, false
	}
	c, done := p.GetTypeCheckerForFile(ctx, file)
	defer done()
	src := files[entry]
	lines := strings.Split(src, "\n")
	starts := make([]int, len(lines))
	for j := 1; j < len(lines); j++ {
		starts[j] = starts[j-1] + len(lines[j-1]) + 1
	}
	var hints hintWriter
	count := 0
	for row, raw := range strings.Split(string(js), "\n") {
		line := strings.TrimSpace(raw)
		if !strings.HasPrefix(line, "function ") {
			continue
		}
		name, args, ok := strings.Cut(line[9:], "(")
		if !ok {
			continue
		}
		args, _, ok = strings.Cut(args, ")")
		if !ok || args == "" {
			continue
		}
		base := strings.Index(raw, "(") + 1
		for index, arg := range strings.Split(args, ",") {
			id := strings.TrimSpace(arg)
			at := base + strings.Index(arg, id)
			base += len(arg) + 1
			if !utf8.ValidString(id) || id == "" || len(raw[:at]) != utf8.RuneCountInString(raw[:at]) {
				continue
			}
			orig, ok := mapping[point{row, at}]
			if !ok || orig.line < 0 || orig.line >= len(lines) {
				continue
			}
			off := offset(lines[orig.line], orig.col)
			if off < 0 || !strings.HasPrefix(lines[orig.line][off:], id) {
				continue
			}
			node := astnav.GetTokenAtPosition(file, starts[orig.line]+off)
			if node == nil || node.Kind != ast.KindIdentifier || node.Text() != id {
				continue
			}
			typ := c.TypeToString(c.GetTypeAtLocation(node))
			kind, _, _ := strings.Cut(typ, "<")
			switch kind {
			case "Int32Array", "Uint32Array", "Float64Array", "number", "string", "boolean":
			default:
				kind = "unknown"
			}
			hints.put(row+1, index+1, name, kind, id, 0, 0)
			count++
		}
	}
	// Associate TS expressions with their generated containing function. A fact is
	// emitted only from an exactly mapped token. Reject ambiguous rendered names.
	outLines := strings.Split(string(js), "\n")
	owners := map[string]int{}
	for row, raw := range outLines {
		s := strings.TrimSpace(raw)
		s = strings.TrimPrefix(s, "function ")
		name, _, ok := strings.Cut(s, "(")
		if !ok || !strings.HasSuffix(s, "{") || strings.ContainsAny(name, " =.") {
			continue
		}
		if _, exists := owners[name]; exists {
			owners[name] = -1
		} else {
			owners[name] = row + 1
		}
	}
	seen := map[*ast.Node]bool{}
	facts := 0
	// Iterate in generated order, without depending on Go map iteration order.
	for row, raw := range outLines {
		for col := range raw {
			orig, ok := mapping[point{row, col}]
			if !ok || orig.line < 0 || orig.line >= len(lines) {
				continue
			}
			off := offset(lines[orig.line], orig.col)
			if off < 0 {
				continue
			}
			tok := astnav.GetTokenAtPosition(file, starts[orig.line]+off)
			if tok == nil {
				continue
			}
			owner := tok
			for owner != nil && owner.Kind != ast.KindFunctionDeclaration && owner.Kind != ast.KindMethodDeclaration {
				if owner.Kind == ast.KindArrowFunction || owner.Kind == ast.KindFunctionExpression {
					owner = nil
					break
				}
				owner = owner.Parent
			}
			if owner == nil || owner.Name() == nil || owner.Name().Kind != ast.KindIdentifier {
				continue
			}
			name := owner.Name().Text()
			def := owners[name]
			if def <= 0 || def > row+1 {
				continue
			}
			for node := tok; node != nil && node != owner; node = node.Parent {
				if seen[node] {
					continue
				}
				seen[node] = true
				info := ""
				switch node.Kind {
				case ast.KindBinaryExpression:
					b := node.AsBinaryExpression()
					if c.TypeToString(c.GetTypeAtLocation(node)) != "number" {
						continue
					}
					switch b.OperatorToken.Kind {
					case ast.KindPlusToken:
						info = "add"
					case ast.KindCaretToken:
						info = "xor"
					case ast.KindBarToken:
						info = "or"
					case ast.KindMinusToken:
						info = "sub"
					default:
						continue
					}
					info = "op." + info + ".number"
				case ast.KindPropertyAccessExpression:
					p := node.AsPropertyAccessExpression()
					sym := c.GetSymbolAtLocation(node.Name())
					if sym == nil || sym.ValueDeclaration == nil || sym.ValueDeclaration.Kind != ast.KindPropertyDeclaration {
						continue
					}
					if c.TypeToString(c.GetTypeAtLocation(node)) != "number" {
						continue
					}
					info = "field." + c.TypeToString(c.GetTypeAtLocation(p.Expression)) + "." + sym.Name + ".number"
				case ast.KindCallExpression:
					callee := node.AsCallExpression().Expression
					if callee.Kind != ast.KindPropertyAccessExpression {
						continue
					}
					sig := c.GetResolvedSignature(node)
					if sig == nil || sig.Declaration() == nil || sig.Declaration().Kind != ast.KindMethodDeclaration {
						continue
					}
					if c.TypeToString(c.GetReturnTypeOfSignature(sig)) != "number" {
						continue
					}
					method := sig.Declaration().Name()
					if method == nil || method.Kind != ast.KindIdentifier || owners[method.Text()] <= 0 {
						continue
					}
					info = "method." + c.TypeToString(c.GetTypeAtLocation(callee.AsPropertyAccessExpression().Expression)) + "." + method.Text() + "." + strconv.Itoa(owners[method.Text()]) + ".number"
				default:
					continue
				}
				if strings.ContainsAny(info, " \n\t") {
					continue
				}
				hints.put(def, 0, name, info, "", row+1, col)
				facts++
			}
		}
	}
	println("expression_facts", facts)

	println("hints", count, "bytes", hints.Len(), "check_map_us", (goos.Nanotime()-start)/1000)
	mem("checked")
	goos.Yield()
	// tsgo positions are UTF-8 offsets. zcode's query API speaks UTF-16.
	cu := make([]int, len(src)+1)
	units := 0
	for i, r := range src {
		cu[i] = units
		units++
		if r > 65535 {
			units++
		}
	}
	cu[len(src)] = units
	var index blob
	var visit func(*ast.Node) bool
	visit = func(node *ast.Node) bool {
		if node.Kind != ast.KindIdentifier {
			return node.ForEachChild(visit)
		}
		sym := c.GetSymbolAtLocation(node)
		if sym == nil {
			return false
		}
		name := node.Text()
		end := node.End()
		start := end - len(name)
		if start < 0 || end > len(src) || src[start:end] != name || len(name) > 512 {
			return false
		}
		typ := c.TypeToString(c.GetTypeAtLocation(node))
		if len(typ) > 1024 || strings.ContainsAny(typ, "\t\r\n\x00") {
			return false
		}
		pos, size := -1, 0
		if decl := sym.ValueDeclaration; decl != nil {
			root := decl
			for root.Parent != nil {
				root = root.Parent
			}
			if root == file.AsNode() {
				if id := decl.Name(); id != nil && id.Kind == ast.KindIdentifier {
					a, b := id.End()-len(id.Text()), id.End()
					if a >= 0 && b <= len(src) && src[a:b] == id.Text() {
						pos, size = cu[a], cu[b]-cu[a]
					}
				}
			}
		}
		index.number(cu[start])
		index.number(cu[end] - cu[start])
		index.number(pos)
		index.number(size)
		index.text(name)
		index.text(typ)
		return len(index) > 256*1024
	}
	if file.AsNode().ForEachChild(visit) {
		index = nil
	}
	return pack(entry, files, js, hints, index)

}

type blob []byte

func (b *blob) number(n int) { *b = binary.LittleEndian.AppendUint32(*b, uint32(n)) }
func (b *blob) text(s string) {
	if len(s) > 65535 {
		panic("CZC oversized string")
	}
	*b = binary.LittleEndian.AppendUint16(*b, uint16(len(s)))
	*b = append(*b, s...)
}

type hintWriter struct {
	data    blob
	invalid bool
}

func (h *hintWriter) Len() int { return len(h.data) }
func (h *hintWriter) put(row, slot int, name, kind, _ string, _, _ int) {
	if row < 1 || slot < 0 || slot > 255 || len(name) > 65535 || len(kind) > 65535 {
		h.invalid = true
		return
	}
	h.data.number(row)
	h.data = append(h.data, byte(slot))
	h.data.text(name)
	h.data.text(kind)
}
func pack(entry string, files map[string]string, js []byte, records hintWriter, index blob) ([]byte, bool) {
	var manifest, loc blob
	paths := []string{entry}
	for path := range files {
		if path != entry && strings.HasPrefix(path, "/sd/") {
			paths = append(paths, path)
		}
	}
	sort.Strings(paths[1:])
	for _, path := range paths {
		if len(path) > 511 {
			return nil, false
		}
		manifest.text(path)
		manifest.number(len(files[path]))
		hash := sha256.Sum256([]byte(files[path]))
		manifest = append(manifest, hash[:]...)
	}
	for j, line := range strings.Split(string(js), "\n") {
		if strings.HasPrefix(line, "// sd:") {
			records.put(j+1, 0, "module", "source."+line[6:], "", 0, 0)
		}
	}
	if records.invalid {
		return nil, false
	}
	h := records.data
	t := api.Transform(string(js), api.TransformOptions{
		Sourcefile: "bundle.js", MinifyWhitespace: true, Target: api.ES2022,
		Sourcemap: api.SourceMapExternal, SourcesContent: api.SourcesContentExclude,
		Charset: api.CharsetASCII, LegalComments: api.LegalCommentsNone,
	})
	if len(t.Errors) != 0 || len(t.Code) == 0 {
		println("minify failed")
		return nil, false
	}
	mp, ok := decode(t.Map, "bundle.js")
	if !ok || len(mp) == 0 {
		println("transform map", string(t.Map[:min(100, len(t.Map))]))
		return nil, false
	}
	var prev int
	for j, line := range strings.Split(string(t.Code), "\n") {
		for k := 0; k <= len(line); k++ {
			if v, ok := mp[point{j, k}]; ok && (prev != v.line+1 || k == 0) {
				loc.number(j + 1)
				loc.number(k + 1)
				loc.number(v.line + 1)
				prev = v.line + 1
			}
		}
	}
	b := blob("CZC1")
	b.number(1)
	for _, part := range []blob{manifest, t.Code, h, index, loc} {
		b.number(len(part))
	}
	b.number(0)
	hash := sha256.New()
	hash.Write(b)
	b = append(b, make([]byte, 32)...)
	for _, part := range []blob{manifest, t.Code, h, index, loc} {
		b = append(b, part...)
	}
	if len(b) > 1<<20 {
		return nil, false
	}
	hash.Write(b[64:])
	copy(b[32:], hash.Sum(nil))
	println("CZC", len(b), "js", len(js), len(t.Code), "hints", len(h), "index", len(index), "map", len(loc), "deps", len(paths))
	return b, true
}
