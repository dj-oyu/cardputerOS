//go:build czoxide

package main

import (
	"context"
	"runtime/debug"
	"runtime/goos"
	"sort"
	"strconv"
	"strings"
	"unicode/utf16"
	"unicode/utf8"

	"github.com/microsoft/typescript-go/internal/ast"
	"github.com/microsoft/typescript-go/internal/astnav"
	"github.com/microsoft/typescript-go/internal/locale"
	"github.com/microsoft/typescript-go/internal/scanner"
)

// A draft can end at a dot or contain type errors. Ask the same checker
// used by CZC before bundling, without publishing an executable cache.
func editorQuery(entry, text, kind string, pos int, query string) int32 {
	defer debug.SetMemoryLimit(debug.SetMemoryLimit(40 << 20))
	ctx := context.Background()
	files := map[string]string{entry: text}
	p, fs := programFor(entry, files, true)
	file := p.GetSourceFile(entry)
	at := offset(text, pos)
	if file == nil || at < 0 || fs.overflow {
		return 1
	}
	var rows strings.Builder
	count := 0
	units := func(s string) int {
		n := 0
		for _, r := range s {
			n += utf16.RuneLen(r)
		}
		return n
	}
	add := func(sf *ast.SourceFile, start, end int, label string) {
		path := sf.FileName()
		src, ok := files[path]
		if !ok || !(strings.HasPrefix(path, "/sd/") || strings.HasPrefix(path, "/wt/")) || start < 0 || end < start || end > len(src) || count >= 64 {
			return
		}
		if strings.ContainsAny(path, "\t\n\r\x00") {
			return
		}
		label = strings.Join(strings.Fields(strings.ReplaceAll(label, "\x00", " ")), " ")
		if label == "" {
			return
		}
		if len(label) > 240 {
			for i := range label {
				if i >= 240 {
					label = label[:i]
					break
				}
			}
		}
		row := strconv.Itoa(units(src[:start])) + "\t" + strconv.Itoa(units(src[start:end])) + "\t" + label
		if path != entry {
			row += "\t" + path
		}
		if rows.Len()+len(row)+2 >= 65536 {
			return
		}
		rows.WriteString(row + "\n")
		count++
	}
	finish := func() int32 {
		if fs.overflow {
			return 1
		}
		if rows.Len() == 0 {
			rows.WriteByte('\n')
		}
		goos.PublishBundle([]byte(rows.String()))
		return 0
	}
	if kind == "check" {
		ds := append([]*ast.Diagnostic(nil), p.GetSyntacticDiagnostics(ctx, file)...)
		ds = append(ds, p.GetSemanticDiagnostics(ctx, file)...)
		sort.SliceStable(ds, func(i, j int) bool { return ds[i].Pos() < ds[j].Pos() })
		for _, d := range ds {
			if d.Pos() < 0 || d.File() != file {
				continue
			}
			line, col := scanner.GetECMALineAndUTF16CharacterOfPosition(file, d.Pos())
			label := "TS" + strconv.Itoa(int(d.Code())) + " " + strconv.Itoa(line+1) + ":" + strconv.Itoa(int(col)+1) + " " + d.Localize(locale.Default)
			add(file, d.Pos(), d.Pos()+d.Len(), label)
			if count == 64 {
				break
			}
		}
		return finish()
	}
	c, done := p.GetTypeCheckerForFile(ctx, file)
	defer done()
	_, prevWidth := utf8.DecodeLastRuneInString(text[:at])
	token := astnav.GetTokenAtPosition(file, at)
	if kind == "complete" {
		start, end := at, at
		if at > 0 {
			token = astnav.GetTokenAtPosition(file, at-prevWidth)
		}
		if token == nil {
			return finish()
		}
		if token.Kind == ast.KindIdentifier && token.End() >= at {
			left := astnav.GetStartOfNode(token, file, false)
			if left <= at {
				start, end = left, token.End()
			}
		}
		prefix := strings.ToLower(text[start:at])
		var symbols []*ast.Symbol
		if parent := token.Parent; parent != nil && parent.Kind == ast.KindPropertyAccessExpression && parent.AsPropertyAccessExpression().Expression.End() <= start {
			receiver := parent.AsPropertyAccessExpression().Expression
			symbols = c.GetPropertiesOfType(c.GetNonNullableType(c.GetTypeAtLocation(receiver)))
		} else {
			symbols = c.GetSymbolsInScope(token, ast.SymbolFlagsValue|ast.SymbolFlagsType|ast.SymbolFlagsNamespace|ast.SymbolFlagsAlias)
		}
		var names []string
		for _, sym := range symbols {
			if len(sym.Name) <= 180 && !strings.HasPrefix(sym.Name, "__@") && strings.HasPrefix(strings.ToLower(sym.Name), prefix) {
				names = append(names, sym.Name)
			}
		}
		sort.Strings(names)
		for _, name := range names {
			add(file, start, end, name)
			if count == 64 {
				break
			}
		}
		return finish()
	}
	if at > 0 && (token == nil || token.Kind != ast.KindIdentifier) {
		token = astnav.GetTokenAtPosition(file, at-prevWidth)
	}
	canonical := func(s *ast.Symbol) *ast.Symbol {
		if s != nil && s.Flags&ast.SymbolFlagsAlias != 0 {
			return c.GetAliasedSymbol(s)
		}
		return s
	}
	var target *ast.Symbol
	if kind != "symbols" {
		if token == nil || token.Kind != ast.KindIdentifier {
			return finish()
		}
		target = canonical(c.GetSymbolAtLocation(token))
		if target == nil {
			return finish()
		}
	}
	switch kind {
	case "hover":
		add(file, astnav.GetStartOfNode(token, file, false), token.End(), token.Text()+": "+c.TypeToString(c.GetTypeAtLocation(token)))
	case "definition":
		for _, decl := range target.Declarations {
			sf := ast.GetSourceFileOfNode(decl)
			if sf == nil || !(strings.HasPrefix(sf.FileName(), "/sd/") || strings.HasPrefix(sf.FileName(), "/wt/")) {
				continue
			}
			if id := decl.Name(); id != nil && id.Kind == ast.KindIdentifier {
				add(sf, astnav.GetStartOfNode(id, sf, false), id.End(), id.Text())
			}
		}
	case "symbols", "references":
		needle := strings.ToLower(query)
		for _, sf := range p.SourceFiles() {
			if !(strings.HasPrefix(sf.FileName(), "/sd/") || strings.HasPrefix(sf.FileName(), "/wt/")) {
				continue
			}
			var visit func(*ast.Node) bool
			visit = func(n *ast.Node) bool {
				if n.Kind != ast.KindIdentifier {
					return n.ForEachChild(visit)
				}
				if target == nil && !strings.Contains(strings.ToLower(n.Text()), needle) {
					return false
				}
				sym := c.GetSymbolAtLocation(n)
				if sym == nil {
					return false
				}
				if target != nil {
					if canonical(sym) != target {
						return false
					}
				} else {
					declaration := false
					for _, decl := range sym.Declarations {
						if decl == n.Parent && decl.Name() == n {
							declaration = true
							break
						}
					}
					if !declaration {
						return false
					}
				}
				start := astnav.GetStartOfNode(n, sf, false)
				line, _ := scanner.GetECMALineAndUTF16CharacterOfPosition(sf, start)
				add(sf, start, n.End(), n.Text()+"  "+strconv.Itoa(line+1))
				return count == 64
			}
			if sf.AsNode().ForEachChild(visit) {
				break
			}
		}
	default:
		return 1
	}
	return finish()
}
