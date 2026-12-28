//go:build tsgo

package main

import (
	"strconv"

	"github.com/microsoft/typescript-go/internal/ast"
	"github.com/microsoft/typescript-go/internal/locale"
	"github.com/microsoft/typescript-go/internal/scanner"
)

func report(file *ast.SourceFile, diags []*ast.Diagnostic) int32 {
	return reportDiagnostics(file, diags, false)
}

func reportDiagnostics(file *ast.SourceFile, diags []*ast.Diagnostic, compact bool) int32 {
	for i, d := range diags {
		if i == 3 {
			break
		}
		if d.File() == nil || d.Pos() < 0 {
			println("TS"+strconv.Itoa(int(d.Code())), d.Localize(locale.Default))
			continue
		}
		line, col := scanner.GetECMALineAndUTF16CharacterOfPosition(file, d.Pos())
		code := "TS" + strconv.Itoa(int(d.Code()))
		position := strconv.Itoa(line+1) + ":" + strconv.Itoa(int(col)+1)
		if compact {
			println(code, position, d.Localize(locale.Default))
		} else {
			println(code, position, "byte", d.Pos(), "length", d.Len(), d.Localize(locale.Default))
		}
	}
	if len(diags) > 0 {
		return 1
	}
	return 0
}
