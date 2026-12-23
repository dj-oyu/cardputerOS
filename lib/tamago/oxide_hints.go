//go:build czoxide

package main

import (
	"context"
	"crypto/sha256"
	"embed"
	"encoding/binary"
	"encoding/json"
	"runtime"
	"runtime/debug"
	"runtime/goos"
	"sort"
	"strconv"
	"strings"

	"github.com/evanw/esbuild/pkg/api"
	"github.com/microsoft/typescript-go/internal/ast"
	"github.com/microsoft/typescript-go/internal/astnav"
	"github.com/microsoft/typescript-go/internal/bundled/libs"
	"github.com/microsoft/typescript-go/internal/checker"
	"github.com/microsoft/typescript-go/internal/compiler"
	"github.com/microsoft/typescript-go/internal/core"
	"github.com/microsoft/typescript-go/internal/parser"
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
type sourcePoint struct {
	point
	path string
}
type point struct{ line, col int }

// Both axes of a Source Map use zero-based UTF-16 columns. Only exact
// token starts qualify. Never borrow the previous span.
func decode(data []byte, entry string, origins *hintWriter) (map[point]sourcePoint, bool) {
	var sm sourceMap
	if json.Unmarshal(data, &sm) != nil {
		return nil, false
	}
	loc := map[point]sourcePoint{}
	file, line, col := 0, 0, 0
	sdk := false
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
			path := strings.TrimPrefix(sm.Sources[file], "sd:")
			// SDK sources have no tsgo source file. Decode their VLQ deltas
			// but never retain one map entry per token in the runtime.
			builtin := strings.HasPrefix(sm.Sources[file], "builtin:")
			if origins != nil && builtin != sdk {
				sdk = builtin
				kind := "source.user"
				if sdk {
					kind = "source.sdk"
				}
				origins.put(row+1, 255, "origin", kind, "", 0, 0)
			}
			if entry == "" && builtin {
				continue
			}
			if entry == "" || path == entry {
				loc[point{row, gen}] = sourcePoint{point{line, col}, path}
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
	// Leave room for the image, stacks and the final esbuild pass in the compiler arena.
	previousLimit := debug.SetMemoryLimit(40 << 20)
	defer debug.SetMemoryLimit(previousLimit)
	// A deep dependency graph can exhaust the arena before the next
	// soft-limit collection. Keep the heap growth between cycles bounded.
	if len(files) > 1 {
		growth := debug.SetGCPercent(35)
		defer debug.SetGCPercent(growth)
	}
	hints := hintWriter{calls: make(map[point]callHint), fields: make(map[point]fieldHint)}
	mapping, ok := decode(data, "", &hints)
	if !ok || len(mapping) == 0 {
		println("invalid map", len(mapping), string(data[:min(140, len(data))]))
		return nil, false
	}
	ctx := context.Background()
	p, fs := programFor(entry, files, false)
	file := p.GetSourceFile(entry)
	if file == nil {
		return nil, false
	}
	diag := p.GetSemanticDiagnostics(ctx, file)
	if fs.overflow {
		println("declaration inputs exceed 1 MiB")
		return nil, false
	}
	println("program", len(p.SourceFiles()), "diagnostics", len(diag), "globals", len(p.GetGlobalDiagnostics(ctx)), "mapped", len(mapping))
	reportDiagnostics(file, diag, true)
	reportDiagnostics(file, p.GetGlobalDiagnostics(ctx), true)
	if len(diag) != 0 || len(p.GetGlobalDiagnostics(ctx)) != 0 {
		return nil, false
	}
	c, done := p.GetTypeCheckerForFile(ctx, file)
	src := files[entry]

	// Match lexical scopes by exact token pairs, not by spelling of a function
	// name. The VM identifies anonymous functions by generated line alone.
	out := string(js)
	gen := parser.ParseSourceFile(ast.SourceFileParseOptions{FileName: "/bundle.js", Path: tspath.Path("/bundle.js")}, out, core.GetScriptKindFromFileName("/bundle.js"))
	lineStarts := func(s string) []int {
		a := []int{0}
		for i, r := range s {
			if r == '\n' {
				a = append(a, i+1)
			}
		}
		return a
	}
	starts := lineStarts(out)
	rowOf := func(pos int) int { return sort.Search(len(starts), func(i int) bool { return starts[i] > pos }) }
	type binding struct {
		row       int
		name      string
		owner     *ast.Node
		ambiguous bool
	}
	type match struct {
		tok   *ast.Node
		fn    *binding
		slot  int
		field point
		key   point
		gen   *ast.Node
	}
	var matches []match
	rows := map[int]int{}
	owners := map[*ast.Node]*binding{}
	sources := map[string][]int{}
	params := map[*ast.Node]int{}
	var current *binding
	var collect func(*ast.Node) bool
	collect = func(n *ast.Node) bool {
		if ast.IsFunctionLikeDeclaration(n) {
			prev := current
			// Oxide records the class token as the definition of both base
			// and derived constructors (frontend/compiler/class.rs).
			definition := n
			if n.Kind == ast.KindConstructor {
				definition = n.Parent
			}
			row := rowOf(astnav.GetStartOfNode(definition, gen, false))
			rows[row]++
			name := "@anonymous"
			switch n.Kind {
			case ast.KindFunctionDeclaration, ast.KindMethodDeclaration, ast.KindFunctionExpression, ast.KindGetAccessor, ast.KindSetAccessor:
				if id := n.Name(); id != nil && id.Kind == ast.KindIdentifier {
					name = id.Text()
				}
			case ast.KindConstructor:
				if id := n.Parent.Name(); id != nil && id.Kind == ast.KindIdentifier {
					name = id.Text()
				}
			}
			current = &binding{row: row, name: name}
			for i, param := range n.Parameters() {
				params[param.Name()] = i + 1
			}
			n.ForEachChild(collect)
			current = prev
			return false
		}
		if current == nil || (n.Kind != ast.KindIdentifier && n.Kind != ast.KindPrivateIdentifier) {
			return n.ForEachChild(collect)
		}
		pos := astnav.GetStartOfNode(n, gen, false)
		row := rowOf(pos) - 1
		col := 0
		for _, r := range out[starts[row]:pos] {
			col++
			if r > 65535 {
				col++
			}
		}
		orig, ok := mapping[point{row, col}]
		if !ok || orig.line < 0 || (orig.path != entry && !strings.HasSuffix(orig.path, ".ts") && !strings.HasSuffix(orig.path, ".tsx")) {
			return false
		}
		sf := p.GetSourceFile(orig.path)
		if sf == nil {
			return false
		}
		text := files[orig.path]
		a := sources[orig.path]
		if a == nil {
			a = lineStarts(text)
			sources[orig.path] = a
		}
		if orig.line >= len(a) {
			return false
		}
		end := len(text)
		if orig.line+1 < len(a) {
			end = a[orig.line+1] - 1
		}
		off := offset(text[a[orig.line]:end], orig.col)
		if off < 0 {
			return false
		}
		at := a[orig.line] + off
		tok := astnav.GetTokenAtPosition(sf, at)
		if tok == nil || tok.Kind != n.Kind || astnav.GetStartOfNode(tok, sf, false) != at {
			return false
		}
		owner := tok.Parent
		for owner != nil && !ast.IsFunctionLikeDeclaration(owner) {
			owner = owner.Parent
		}
		if owner == nil {
			return false
		}
		if current.owner != nil && current.owner != owner {
			current.ambiguous = true
			return false
		}
		current.owner = owner
		if old := owners[owner]; old != nil && old != current {
			old.ambiguous = true
			current.ambiguous = true
		}
		owners[owner] = current
		slot := params[n]
		if tok.Parent.Kind != ast.KindParameter || tok.Parent.Name() != tok {
			slot = 0
		}
		m := match{tok: tok, fn: current, slot: slot, key: point{row, col}, gen: n}
		if n.Parent.Kind == ast.KindPropertyAccessExpression && n.Parent.Name() == n && n.Text() == tok.Text() {
			m.field = point{row, col}
		}
		matches = append(matches, m)
		return false
	}
	gen.AsNode().ForEachChild(collect)
	valid := func(b *binding) bool { return b != nil && !b.ambiguous && rows[b.row] == 1 }

	count, facts := 0, 0
	intrinsicLength := func(t *checker.Type) bool {
		return t.Flags()&checker.TypeFlagsStringLike != 0 || c.IsArrayType(t) || checker.IsTupleType(t)
	}
	// Capture signature facts independently of the consumer's inline policy.
	typeName := func(t *checker.Type) string {
		if t == nil {
			return "unknown"
		}
		name := c.TypeToString(t)
		if len(name) > 128 || strings.ContainsAny(name, "\t\n\r\x00") {
			return "unknown"
		}
		return name
	}
	seen := map[*ast.Node]bool{}
	for _, m := range matches {
		if !valid(m.fn) {
			continue
		}
		def, name, owner, tok := m.fn.row, m.fn.name, m.fn.owner, m.tok
		if call, form := callAt(tok); call != nil {
			if generated, kind := callAt(m.gen); generated != nil && kind == form {
				if sig := c.GetResolvedSignature(call); sig != nil && sig.Declaration() != nil {
					target := 0
					if b := owners[sig.Declaration()]; valid(b) {
						target = b.row
					}
					args := make([]string, 0, len(call.Arguments()))
					for _, arg := range call.Arguments() {
						args = append(args, typeName(c.GetTypeAtLocation(arg)))
					}
					result := typeName(c.GetReturnTypeOfSignature(sig))
					detail, _ := json.Marshal([]any{tok.Text(), args})
					if len(detail) <= 1024 {
						hints.calls[m.key] = callHint{def, name, form + "." + strconv.Itoa(target) + "." + result + "\t" + string(detail)}
					}
				}
			}
		}
		if tok.Kind == ast.KindPrivateIdentifier {
			continue
		}
		if m.slot > 0 && m.slot < 8 {
			t := c.GetTypeAtLocation(tok)
			kind := ""
			switch t.Flags() {
			case checker.TypeFlagsString:
				kind = "string"
			case checker.TypeFlagsNumber:
				kind = "number"
			case checker.TypeFlagsBoolean | checker.TypeFlagsUnion:
				kind = "boolean"
			default:
				if sym := t.Symbol(); sym != nil {
					kind = sym.Name
				}
			}
			switch kind {
			case "Int32Array", "Uint32Array", "Float64Array", "number", "string", "boolean":
			default:
				kind = "unknown"
			}
			if kind != "unknown" || owner.Kind == ast.KindFunctionDeclaration {
				hints.put(def, m.slot, name, kind, tok.Text(), 0, 0)
				count++
			}
		}

		for node := tok; node != nil && node != owner; node = node.Parent {
			// Bind a read only at the mapped property token, never at
			// another token in the same expression (including its receiver).
			if node.Kind == ast.KindPropertyAccessExpression && (node.Name() != tok || m.field == (point{})) {
				continue
			}
			if seen[node] {
				continue
			}
			seen[node] = true
			info := ""
			switch node.Kind {
			case ast.KindBinaryExpression:
				b := node.AsBinaryExpression()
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
				if c.GetTypeAtLocation(node) != c.GetNumberType() {
					continue
				}
				info = "op." + info + ".number"
			case ast.KindPropertyAccessExpression:
				// The native plan serves GetField. A simple assignment only
				// stores its final property; retain reads of the receiver.
				if parent := node.Parent; parent != nil && parent.Kind == ast.KindBinaryExpression {
					b := parent.AsBinaryExpression()
					if b.Left == node && b.OperatorToken.Kind == ast.KindEqualsToken {
						continue
					}
				}
				sym := c.GetSymbolAtLocation(node.Name())
				if sym == nil || sym.ValueDeclaration == nil {
					continue
				}
				switch sym.ValueDeclaration.Kind {
				case ast.KindPropertyDeclaration, ast.KindPropertySignature, ast.KindPropertyAssignment, ast.KindShorthandPropertyAssignment:
				default:
					continue
				}
				kind := "slot"
				switch c.GetTypeAtLocation(node).Flags() {
				case checker.TypeFlagsString:
					kind = "string"
				case checker.TypeFlagsNumber:
					kind = "number"
				case checker.TypeFlagsBoolean | checker.TypeFlagsUnion:
					kind = "boolean"
				}
				// Native object slots cannot implement the intrinsic length
				// of a primitive string, array or tuple.
				if sym.Name == "length" {
					receiver := c.GetTypeAtLocation(node.AsPropertyAccessExpression().Expression)
					skip := intrinsicLength(receiver)
					if receiver.IsUnion() {
						skip = true
						for _, part := range receiver.Types() {
							if !intrinsicLength(part) {
								skip = false
								break
							}
						}
					}
					if skip {
						continue
					}
				}
				hints.fields[m.field] = fieldHint{def, name, tok.Text(), kind}
				facts++
				continue

			default:
				continue
			}
			if strings.ContainsAny(info, " \n\t") {
				continue
			}
			hints.put(def, 0, name, info, "", 0, 0)
			facts++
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
	done()
	if len(js) >= 256<<10 {
		// Release the checker and first AST before the minification pass.
		runtime.GC()
		mem("before_pack")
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

// Identify the callee token itself. Never attribute a nested argument's
// signature to the enclosing call. A property can be interface-dispatched.
func callAt(key *ast.Node) (*ast.Node, string) {
	expr := key
	form := "function"
	if key.Parent.Kind == ast.KindPropertyAccessExpression && key.Parent.Name() == key {
		expr = key.Parent
		form = "property"
	}
	for expr.Parent.Kind == ast.KindElementAccessExpression && expr.Parent.AsElementAccessExpression().Expression == expr {
		expr = expr.Parent
		form = "element"
	}
	n := expr.Parent
	if n.Kind == ast.KindCallExpression && n.AsCallExpression().Expression == expr {
		return n, form
	}
	if n.Kind == ast.KindNewExpression && n.AsNewExpression().Expression == expr {
		return n, "new"
	}
	return nil, ""
}

type callHint struct {
	row      int
	fn, info string
}

type fieldHint struct {
	row           int
	fn, key, kind string
}
type hintWriter struct {
	calls   map[point]callHint
	fields  map[point]fieldHint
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
	t := api.Transform(string(js), api.TransformOptions{
		Sourcefile: "bundle.js", MinifyWhitespace: true, Target: api.ES2022,
		Sourcemap: api.SourceMapExternal, SourcesContent: api.SourcesContentExclude,
		Charset: api.CharsetASCII, LegalComments: api.LegalCommentsNone,
	})
	if len(t.Errors) != 0 || len(t.Code) == 0 {
		println("minify failed")
		return nil, false
	}
	mp, ok := decode(t.Map, "bundle.js", nil)
	if !ok || len(mp) == 0 {
		println("transform map", string(t.Map[:min(100, len(t.Map))]))
		return nil, false
	}
	// Resolve final positions after whitespace minification. Oxide uses
	// the opening paren, except for return calls (parser/statements.rs).
	if len(records.calls) > 0 {
		code := string(t.Code)
		final := parser.ParseSourceFile(ast.SourceFileParseOptions{FileName: "/min.js", Path: tspath.Path("/min.js")}, code, core.GetScriptKindFromFileName("/min.js"))
		starts := []int{0}
		for i, b := range t.Code {
			if b == '\n' {
				starts = append(starts, i+1)
			}
		}
		locate := func(pos int) point {
			r := sort.Search(len(starts), func(i int) bool { return starts[i] > pos }) - 1
			return point{r, pos - starts[r]}
		}
		var walk func(*ast.Node) bool
		walk = func(key *ast.Node) bool {
			if key.Kind != ast.KindIdentifier && key.Kind != ast.KindPrivateIdentifier {
				return key.ForEachChild(walk)
			}
			call, form := callAt(key)
			if call == nil {
				return false
			}
			v, ok := mp[locate(astnav.GetStartOfNode(key, final, false))]
			if !ok {
				return false
			}
			h, ok := records.calls[v.point]
			if !ok || !strings.HasPrefix(h.info, form+".") {
				return false
			}
			pos := key.End()
			if form == "element" {
				pos = call.AsCallExpression().Expression.End()
			}
			if pos >= len(code) || code[pos] != '(' {
				return false
			}
			if form != "new" && call.Parent.Kind == ast.KindReturnStatement {
				pos = astnav.GetStartOfNode(call.Parent, final, false)
			}
			pt := locate(pos)
			records.put(h.row, 0, h.fn, "call."+strconv.Itoa(pt.line+1)+":"+strconv.Itoa(pt.col+1)+"."+h.info, "", 0, 0)
			return false
		}
		final.AsNode().ForEachChild(walk)
	}
	var prev int
	for j, line := range strings.Split(string(t.Code), "\n") {
		for k := 0; k <= len(line); k++ {
			v, ok := mp[point{j, k}]
			if !ok {
				continue
			}
			// Output is ASCII. Oxide's GetField position is the one-based
			// column of the dot, just before the zero-based key offset.
			if f, found := records.fields[v.point]; found && k > 0 && line[k-1] == '.' && strings.HasPrefix(line[k:], f.key) {
				col := k
				if k >= 2 && line[k-2] == '?' {
					col--
				}
				records.put(f.row, 0, f.fn, "field."+strconv.Itoa(j+1)+":"+strconv.Itoa(col)+"."+f.key+"."+f.kind, "", 0, 0)
			}
			if prev != v.line+1 || k == 0 {
				loc.number(j + 1)
				loc.number(k + 1)
				loc.number(v.line + 1)
				prev = v.line + 1
			}
		}
	}
	// An ignored slot keeps CZC1 readable by existing engines. See cz_czc_cached.
	if libs.ShellTag != "" {
		records.put(1, 255, "sdk", libs.ShellTag, "", 0, 0)
	}
	records.put(1, 255, "czc", "graph-v4", "", 0, 0)
	if records.invalid {
		return nil, false
	}
	h := records.data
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

func programFor(entry string, files map[string]string, editor bool) (*compiler.Program, *snapshotFS) {
	files["/lib/lib.es5.d.ts"] = libs.ES5
	// Include the standard groups declaration for both match and exec results.
	files["/lib/lib.es2018.regexp.d.ts"] = libs.RegExp2018
	files["/lib/lib.decorators.d.ts"] = libs.Decorators
	files["/lib/lib.decorators.legacy.d.ts"] = libs.Legacy
	fs := &snapshotFS{editor: editor, FS: iovfs.From(embed.FS{}, true), files: files, missing: make(map[string]bool)}
	opts := &core.CompilerOptions{NoEmit: core.TSTrue, Strict: core.TSTrue, AllowJs: core.TSTrue, SkipLibCheck: core.TSTrue, Target: core.ScriptTargetES2022, Module: core.ModuleKindESNext, ModuleResolution: core.ModuleResolutionKindBundler, Lib: []string{"lib.es5.d.ts", "lib.es2018.regexp.d.ts"}}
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

	return p, fs
}
