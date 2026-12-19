# MicroPython (upstream, unmodified)

This directory is a subset of the MicroPython v1.29.0 release
(https://github.com/micropython/micropython, commit 0fd6c573ea815774668bbb16b8e197c8822368b2), copied by `tools/micropython.py update`.

**Do not edit anything here.** `python3 tools/micropython.py verify` checks
that the content still matches the pin in `CARDPUTER.json`, and the next
`update` replaces the whole directory.  The CardputerOS port (configuration,
HAL, filesystem, `python` command, extra modules) is in `lib/python/`; the
build-time header generator is `tools/mpy_genhdr.py`.

To move to a newer release:

    python3 tools/micropython.py check
    python3 tools/micropython.py update            # or: --version vX.Y.Z
    python3 tools/build.py -B build/image --strict
    python3 tools/micropython.py test

Licence: MIT (`LICENSE`).  Files in `lib/` carry their own notices
(re1.5: BSD, uzlib: zlib licence, crypto-algorithms: public domain).
