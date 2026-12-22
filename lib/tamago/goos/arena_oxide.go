//go:build tamago && arm64 && tscheck && czoxide

package goos

const arenaMiB = 96

func WantsCZC() bool { return invoke(11, 0) != 0 }
