# Hono call census on QEMU

Use the strict build/czc objects and a disposable copy of the matching SD image
with the node runtime. Use the edited XHono.ts fixture from zcode-fixture.py.
The measured graph-v4 CZC SHA-256 was
0f8cdd991e500703af418af0cb00f110014e664a1708042f3646ac4e5d98c28f.
This diagnostic embeds the CZC. Never install the diagnostic kernel.

    TRACE_CALLS=1 SIX_CZC=XHono.ts.czc bash tests/oxide/zcode-link.sh
    mcopy -o -i calls.img@@1048576 tests/oxide/calls.mjs ::
    python3 tools/emu/czrun.py -k build/oxsix/kernel8.img --sd calls.img --timeout 55 \
      --run 'wait boot complete;sleep 1;serial node /sd/calls.mjs\n;waitnew calls-ok;sleep 1' > calls.log 2>&1
    python3 tests/oxide/call-stats.py XHono.ts.czc calls.log

Mode 15, full hints, 60 rounds of 10 synchronous routes. Count executed
JIT calls before specialization and successful arithmetic method inlines after
the result store. Class initialization via call_from_rust is separate. Counts
exclude setup, HTTP transport and entry from the host. Source rows are CZC
identifiers, PCs are local to a unit. The trace changes code layout and
allocation. Use only for frequencies. The checks mirror Wide::new, learn and
method_call and are evaluated independently even when an earlier check fails.

At f35ec1c plus probes, fetch -> #dispatch, #dispatch -> getPath,
#dispatch -> PatternRouter.match and #dispatch -> new Context each ran 600
times with zero inline hits. All four lack method hints, exceed 10 instructions
and fail the arithmetic template. Removing any single restriction admits zero.
The three CallMethod edges each resolve to one code unit (not proof of stable
function object identity). The handler site resolves to ten units. The app's
Mixer.mix control had 3810 hits in 3840 calls.

Hono also issued 600 implicit field initializations, 600 handler calls and
11160 native calls. PatternRouter scanned all ten routes per request (6000
RegExpExec). StringCharCodeAt varied with path length (2760). StringIndexOf
ran 1200 times, StringSlice and ArrayPush 600 each. No inference about cycles
or other routers, middleware or async workloads follows from these counts.

With graph-v4 the identical JS has 226 call records, 184 in Hono modules.
The JIT matched 39 of 57 compiled Hono call instructions outside the bundle
wrapper, including all 11 explicit sites executed during the 600 requests.
Of the four internal JS sites, #dispatch and new Context have matching target
rows. getPath and router.match have signatures only. The element handler has
an any result. The implicit class initializer has no explicit call token.
The arithmetic inliner still recorded 3810 hits on Mixer.mix and zero inside
Hono. CZC grew from 59187 to 80612 bytes. Peak tracked Oxide allocation with
the probes grew from 1153472 to 1158272 bytes.
