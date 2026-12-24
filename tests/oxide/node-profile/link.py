"""Adapt a diagnostic six linker script in a scratch directory only."""
from pathlib import Path
import sys
w,base,link=map(Path,sys.argv[1:])
s=link.read_text()
a='    bridge=build/hint-trace/six.c'
s=s.replace(a,a+f'''
    sed '/JS_SetPropertyStr(c,g,"oxideRoute"/i\\ extern JSValue cz_profile(JSContext*,JSValueConst,int,JSValueConst*); JS_SetPropertyStr(c,g,"__profile",JS_NewCFunction(c,cz_profile,"__profile",1));' "$bridge" > {w}/bridge.c
    bridge={w}/bridge.c''')
s=s.replace('kernel8.map) \\',f"""kernel8.map | sed 's@{base}/lib/liblib_typescript.a@{w}/liblib_typescript.a@') \\""")
assert 'cz_profile' in s and 'liblib_typescript.a' in s
(w/'link.sh').write_text(s)
