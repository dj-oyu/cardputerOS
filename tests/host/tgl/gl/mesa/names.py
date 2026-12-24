"""Declarations (names.h) and wrappers (wrap.inc) of the GLU and GLUT functions, from lib/tgl's own lists."""
import re, sys
out = sys.argv[1]
s=open('lib/tgl/natives.h',encoding='utf-8').read()
k=open('lib/tgl/glconst.h').read()
h=['int gluBuild2DMipmaps(int, int, int, int, int, int, const void *);\n#define tglWidth() 320\n#define tglHeight() 170\n#define tglFps(n) ((void)0)\n#define tglKey(k) 0\n#define KEY_UP 0\n#define KEY_DOWN 0\n#define KEY_LEFT 0\n#define KEY_RIGHT 0\n#define KEY_ENTER 0\ntypedef int GLUquadric; typedef int GLUquadricObj;']
for n,v in re.findall(r'X\((GLUT?_\w+), (\w+)\)',k):
    h.append('#define %s %s'%(n, '((void *)%s)'%v if re.match('GLUT_(BITMAP|STROKE)_',n) else v))
c=[]
for name,sig,decl,does in re.findall(r'X\((glu\w+), "(\S+)", "(.*?)", \w+, 0, (\w+)\)',s):
    if name in('gluErrorString','gluProject','gluUnProject','gluBuild2DMipmaps'): continue
    h.append(decl.replace('GLubyte','unsigned char')+';')
    m=re.match(r'(.*?)(\w+)\((.*)\)$',decl); t=m.group(1).strip()
    args=m.group(3)
    parts=[];d=0;cur=''
    for ch in args:
        d+=ch=='(';d-=ch==')'
        if ch==',' and not d: parts.append(cur.strip());cur='';continue
        cur+=ch
    parts.append(cur.strip())
    if parts==['void']: parts=[]
    names=[(re.search(r'\(\*(\w+)\)',p) or re.search(r'(\w+)$',p)).group(1) for p in parts]
    cells=[]
    for q,l in zip(names,sig[1:]):
        cells.append('{ .f = (float)%s }'%q if l=='f' else '{ .u = (u32)(uintptr_t)%s }'%q)
    if name.startswith(('gluPersp','gluLook','gluOrtho')): continue
    ret={'v':'','i':'return r.i;','w':'return (GLUquadric *)(uintptr_t)r.u;'}[sig[0]]
    c.append('%s { tgl_cell_t a[] = { %s }, r = { 0 }; tgl_n_%s(&run.vm, a, &r, 0, 0); (void)r; %s }'%(decl,', '.join(cells) or '{ 0 }',does,ret))
open(out + '/names.h','w').write('\n'.join(h)+'\n')
open(out + '/wrap.inc','w').write('\n'.join(c)+'\n')
