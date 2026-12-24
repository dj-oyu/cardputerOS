/* What a sketch can call, as X(name, signature, declaration, direct, inlined);
 * the fields are tgl_native_t's (tgl_priv.h).  api.c makes the table of it.
 * The lists of gl1.c and glut.c also name the function that does it. */
#pragma once
#include "run_priv.h"

#define N(name) void tgl_n_##name(tgl_vm_t *vm, const tgl_cell_t *a, tgl_cell_t *ret, u32 nargs, u32 floats)
#define RUN ((tgl_run_t *)vm->user)
#define F(n) a[n].f
#define I(n) a[n].i

bool tgl_finite(tgl_vm_t *vm, const tgl_cell_t *a, int n);      /* traps */
const char *tgl_text(tgl_vm_t *vm, u32 addr);                   /* a string, or NULL after a trap */
u32  tgl_heap_text(tgl_vm_t *vm, const char *s);                /* a copy the sketch can read */
const char *tgl_const_name(u32 value);                          /* "GL_LINE" or "0x1B01" */

/* f(float) under its float and its double name */
#define TGL_MATH1(X, n, op) X(n##f, "ff", "float " #n "f(float x)", n##f, op) X(n, "ff", "float " #n "(float x)", n##f, op)
#define TGL_MATH2(X, n, args) X(n##f, "fff", "float " #n "f(" args ")", n##f, 0) X(n, "fff", "float " #n "(" args ")", n##f, 0)

#define TGL_C_API(X) \
    TGL_MATH1(X, sin, 0) TGL_MATH1(X, cos, 0) TGL_MATH1(X, tan, 0) TGL_MATH1(X, asin, 0) TGL_MATH1(X, acos, 0) TGL_MATH1(X, atan, 0) \
    TGL_MATH1(X, sinh, 0) TGL_MATH1(X, cosh, 0) TGL_MATH1(X, tanh, 0) TGL_MATH1(X, exp, 0) TGL_MATH1(X, exp2, 0) TGL_MATH1(X, log, 0) \
    TGL_MATH1(X, log2, 0) TGL_MATH1(X, log10, 0) TGL_MATH1(X, cbrt, 0) TGL_MATH1(X, round, 0) TGL_MATH1(X, trunc, 0) \
    TGL_MATH1(X, sqrt, TGL_I_SQRT) TGL_MATH1(X, fabs, TGL_I_ABS) TGL_MATH1(X, floor, TGL_I_FLOOR) TGL_MATH1(X, ceil, TGL_I_CEIL) \
    TGL_MATH2(X, atan2, "float y, float x") TGL_MATH2(X, pow, "float x, float y") TGL_MATH2(X, fmod, "float x, float y") \
    TGL_MATH2(X, fmin, "float a, float b") TGL_MATH2(X, fmax, "float a, float b") TGL_MATH2(X, hypot, "float x, float y") \
    TGL_MATH2(X, copysign, "float x, float sign") TGL_MATH2(X, fdim, "float a, float b") \
    X(isnan, "if", "int isnan(float x)", NULL, 0) X(isinf, "if", "int isinf(float x)", NULL, 0) \
    X(isfinite, "if", "int isfinite(float x)", NULL, 0) X(lroundf, "if", "int lroundf(float x)", NULL, 0) \
    X(abs, "ii", "int abs(int x)", NULL, 0) X(labs, "ii", "int labs(int x)", NULL, 0) \
    X(rand, "i", "int rand(void)", NULL, 0) X(srand, "vu", "void srand(unsigned seed)", NULL, 0) \
    X(random, "i", "int random(void)", NULL, 0) X(srandom, "vu", "void srandom(unsigned seed)", NULL, 0) \
    X(drand48, "f", "float drand48(void)", NULL, 0) X(srand48, "vu", "void srand48(unsigned seed)", NULL, 0) \
    X(memset, "wwiu", "void *memset(void *p, int value, unsigned bytes)", NULL, 0) \
    X(memcpy, "wwwu", "void *memcpy(void *to, const void *from, unsigned bytes)", NULL, 0) \
    X(memmove, "wwwu", "void *memmove(void *to, const void *from, unsigned bytes)", NULL, 0) \
    X(memcmp, "iwwu", "int memcmp(const void *a, const void *b, unsigned bytes)", NULL, 0) \
    X(malloc, "wu", "void *malloc(unsigned bytes)", NULL, 0) X(calloc, "wuu", "void *calloc(unsigned count, unsigned bytes)", NULL, 0) \
    X(realloc, "wwu", "void *realloc(void *p, unsigned bytes)", NULL, 0) X(free, "vw", "void free(void *p)", NULL, 0) \
    X(strlen, "us", "unsigned strlen(const char *s)", NULL, 0) X(strcpy, "sss", "char *strcpy(char *to, const char *from)", NULL, 0) \
    X(strncpy, "sssu", "char *strncpy(char *to, const char *from, unsigned n)", NULL, 0) \
    X(strcat, "sss", "char *strcat(char *to, const char *from)", NULL, 0) \
    X(strcmp, "iss", "int strcmp(const char *a, const char *b)", NULL, 0) \
    X(strncmp, "issu", "int strncmp(const char *a, const char *b, unsigned n)", NULL, 0) \
    X(strchr, "ssi", "char *strchr(const char *s, int c)", NULL, 0) X(strrchr, "ssi", "char *strrchr(const char *s, int c)", NULL, 0) \
    X(strstr, "sss", "char *strstr(const char *s, const char *part)", NULL, 0) X(strdup, "ss", "char *strdup(const char *s)", NULL, 0) \
    X(atoi, "is", "int atoi(const char *s)", NULL, 0) X(atof, "fs", "float atof(const char *s)", NULL, 0) \
    X(toupper, "ii", "int toupper(int c)", NULL, 0) X(tolower, "ii", "int tolower(int c)", NULL, 0) \
    X(isdigit, "ii", "int isdigit(int c)", NULL, 0) X(isalpha, "ii", "int isalpha(int c)", NULL, 0) \
    X(isalnum, "ii", "int isalnum(int c)", NULL, 0) X(isspace, "ii", "int isspace(int c)", NULL, 0) \
    X(isupper, "ii", "int isupper(int c)", NULL, 0) X(islower, "ii", "int islower(int c)", NULL, 0) \
    X(printf, "is.", "int printf(const char *format, ...)", NULL, 0) \
    X(fprintf, "iis.", "int fprintf(FILE *stdout_or_stderr, const char *format, ...)", NULL, 0) \
    X(sprintf, "iss.", "int sprintf(char *to, const char *format, ...)", NULL, 0) \
    X(snprintf, "isus.", "int snprintf(char *to, unsigned bytes, const char *format, ...)", NULL, 0) \
    X(puts, "is", "int puts(const char *s)", NULL, 0) X(putchar, "ii", "int putchar(int c)", NULL, 0) \
    X(fflush, "ii", "int fflush(FILE *f)", NULL, 0) \
    X(time, "iw", "int time(void *t)", NULL, 0) X(clock, "i", "int clock(void)", NULL, 0) \
    X(exit, "vi", "void exit(int status)", NULL, 0) X(abort, "v", "void abort(void)", NULL, 0) \
    X(assert, "vi", "void assert(int condition)", NULL, 0) \
    X(__badcall, "vi", "", NULL, 0)

/* gl1.c: these also as `direct` */
void tgl_gl_vertex(tgl_vm_t *vm, float x, float y, float z);
void tgl_gl_end(tgl_vm_t *vm);
void tgl_gl_normal(tgl_vm_t *vm, float x, float y, float z);
void tgl_gl_color3(tgl_vm_t *vm, float r, float g, float b);
void tgl_gl_color4(tgl_vm_t *vm, float r, float g, float b, float a);
void tgl_gl_texcoord(tgl_vm_t *vm, float s, float t);

#define TGL_GL_API(X) \
    X(glBegin, "vi", "void glBegin(int mode)", NULL, 0, glBegin) \
    X(glEnd, "v", "void glEnd(void)", tgl_gl_end, 0, glEnd) \
    X(glVertex3f, "vfff", "void glVertex3f(float x, float y, float z)", tgl_gl_vertex, 0, glVertex3f) \
    X(glVertex2f, "vff", "void glVertex2f(float x, float y)", NULL, 0, glVertex2f) \
    X(glVertex2d, "vff", "void glVertex2d(double x, double y)", NULL, 0, glVertex2d) \
    X(glVertex3d, "vfff", "void glVertex3d(double x, double y, double z)", tgl_gl_vertex, 0, glVertex3d) \
    X(glVertex4f, "vffff", "void glVertex4f(float x, float y, float z, float w)", NULL, 0, glVertex4f) \
    X(glVertex2i, "vii", "void glVertex2i(int x, int y)", NULL, 0, glVertex2i) \
    X(glVertex3i, "viii", "void glVertex3i(int x, int y, int z)", NULL, 0, glVertex3i) \
    X(glVertex2fv, "vp", "void glVertex2fv(const float *v)", NULL, 0, glVertex2fv) \
    X(glVertex3fv, "vp", "void glVertex3fv(const float *v)", NULL, 0, glVertex3fv) \
    X(glVertex4fv, "vp", "void glVertex4fv(const float *v)", NULL, 0, glVertex4fv) \
    X(glVertex2dv, "vp", "void glVertex2dv(const double *v)", NULL, 0, glVertex2dv) \
    X(glVertex3dv, "vp", "void glVertex3dv(const double *v)", NULL, 0, glVertex3dv) \
    X(glVertex2iv, "vw", "void glVertex2iv(const int *v)", NULL, 0, glVertex2iv) \
    X(glVertex3iv, "vw", "void glVertex3iv(const int *v)", NULL, 0, glVertex3iv) \
    X(glNormal3f, "vfff", "void glNormal3f(float x, float y, float z)", tgl_gl_normal, 0, glNormal3f) \
    X(glNormal3d, "vfff", "void glNormal3d(double x, double y, double z)", tgl_gl_normal, 0, glNormal3d) \
    X(glNormal3i, "viii", "void glNormal3i(int x, int y, int z)", NULL, 0, glNormal3i) \
    X(glNormal3fv, "vp", "void glNormal3fv(const float *v)", NULL, 0, glNormal3fv) \
    X(glNormal3dv, "vp", "void glNormal3dv(const double *v)", NULL, 0, glNormal3dv) \
    X(glColor3f, "vfff", "void glColor3f(float r, float g, float b)", tgl_gl_color3, 0, glColor3f) \
    X(glColor4f, "vffff", "void glColor4f(float r, float g, float b, float a)", tgl_gl_color4, 0, glColor4f) \
    X(glColor3d, "vfff", "void glColor3d(double r, double g, double b)", tgl_gl_color3, 0, glColor3d) \
    X(glColor4d, "vffff", "void glColor4d(double r, double g, double b, double a)", tgl_gl_color4, 0, glColor4d) \
    X(glColor3ub, "vuuu", "void glColor3ub(unsigned r, unsigned g, unsigned b)", NULL, 0, glColor3ub) \
    X(glColor4ub, "vuuuu", "void glColor4ub(unsigned r, unsigned g, unsigned b, unsigned a)", NULL, 0, glColor4ub) \
    X(glColor3fv, "vp", "void glColor3fv(const float *v)", NULL, 0, glColor3fv) \
    X(glColor4fv, "vp", "void glColor4fv(const float *v)", NULL, 0, glColor4fv) \
    X(glColor3ubv, "vw", "void glColor3ubv(const GLubyte *v)", NULL, 0, glColor3ubv) \
    X(glColor4ubv, "vw", "void glColor4ubv(const GLubyte *v)", NULL, 0, glColor4ubv) \
    X(glTexCoord2f, "vff", "void glTexCoord2f(float s, float t)", tgl_gl_texcoord, 0, glTexCoord2f) \
    X(glTexCoord2d, "vff", "void glTexCoord2d(double s, double t)", tgl_gl_texcoord, 0, glTexCoord2d) \
    X(glTexCoord2i, "vii", "void glTexCoord2i(int s, int t)", NULL, 0, glTexCoord2i) \
    X(glTexCoord1f, "vf", "void glTexCoord1f(float s)", NULL, 0, glTexCoord1f) \
    X(glTexCoord2fv, "vp", "void glTexCoord2fv(const float *v)", NULL, 0, glTexCoord2fv) \
    X(glRectf, "vffff", "void glRectf(float x1, float y1, float x2, float y2)", NULL, 0, glRectf) \
    X(glRectd, "vffff", "void glRectd(double x1, double y1, double x2, double y2)", NULL, 0, glRectd) \
    X(glRecti, "viiii", "void glRecti(int x1, int y1, int x2, int y2)", NULL, 0, glRecti) \
    X(glMatrixMode, "vi", "void glMatrixMode(int mode)", NULL, 0, glMatrixMode) \
    X(glLoadIdentity, "v", "void glLoadIdentity(void)", NULL, 0, glLoadIdentity) \
    X(glPushMatrix, "v", "void glPushMatrix(void)", NULL, 0, glPushMatrix) \
    X(glPopMatrix, "v", "void glPopMatrix(void)", NULL, 0, glPopMatrix) \
    X(glTranslatef, "vfff", "void glTranslatef(float x, float y, float z)", NULL, 0, glTranslatef) \
    X(glTranslated, "vfff", "void glTranslated(double x, double y, double z)", NULL, 0, glTranslated) \
    X(glRotatef, "vffff", "void glRotatef(float degrees, float x, float y, float z)", NULL, 0, glRotatef) \
    X(glRotated, "vffff", "void glRotated(double degrees, double x, double y, double z)", NULL, 0, glRotated) \
    X(glScalef, "vfff", "void glScalef(float x, float y, float z)", NULL, 0, glScalef) \
    X(glScaled, "vfff", "void glScaled(double x, double y, double z)", NULL, 0, glScaled) \
    X(glLoadMatrixf, "vp", "void glLoadMatrixf(const float *m16)", NULL, 0, glLoadMatrixf) \
    X(glLoadMatrixd, "vp", "void glLoadMatrixd(const double *m16)", NULL, 0, glLoadMatrixd) \
    X(glMultMatrixf, "vp", "void glMultMatrixf(const float *m16)", NULL, 0, glMultMatrixf) \
    X(glMultMatrixd, "vp", "void glMultMatrixd(const double *m16)", NULL, 0, glMultMatrixd) \
    X(glFrustum, "vffffff", "void glFrustum(double l, double r, double b, double t, double near, double far)", NULL, 0, glFrustum) \
    X(glOrtho, "vffffff", "void glOrtho(double l, double r, double b, double t, double near, double far)", NULL, 0, glOrtho) \
    X(gluPerspective, "vffff", "void gluPerspective(double fovy, double aspect, double near, double far)", NULL, 0, gluPerspective) \
    X(gluOrtho2D, "vffff", "void gluOrtho2D(double l, double r, double b, double t)", NULL, 0, gluOrtho2D) \
    X(gluLookAt, "vfffffffff", "void gluLookAt(double ex, double ey, double ez, double cx, double cy, double cz, double ux, double uy, double uz)", NULL, 0, gluLookAt) \
    X(gluProject, "ifffppwwww", "int gluProject(double x, double y, double z, const double *model, const double *proj, const int *view, double *wx, double *wy, double *wz)", NULL, 0, gluProject) \
    X(gluUnProject, "ifffppwwww", "int gluUnProject(double wx, double wy, double wz, const double *model, const double *proj, const int *view, double *x, double *y, double *z)", NULL, 0, gluUnProject) \
    X(glViewport, "viiii", "void glViewport(int x, int y, int w, int h)", NULL, 0, glViewport) \
    X(glClearColor, "vffff", "void glClearColor(float r, float g, float b, float a)", NULL, 0, glClearColor) \
    X(glClearDepth, "vf", "void glClearDepth(double z)", NULL, 0, glClearDepth) \
    X(glClear, "vu", "void glClear(unsigned mask)", NULL, 0, glClear) \
    X(glEnable, "vi", "void glEnable(int cap)", NULL, 0, glEnable) \
    X(glDisable, "vi", "void glDisable(int cap)", NULL, 0, glDisable) \
    X(glIsEnabled, "ii", "int glIsEnabled(int cap)", NULL, 0, glIsEnabled) \
    X(glLightf, "viif", "void glLightf(int light, int name, float v)", NULL, 0, glLightf) \
    X(glLighti, "viii", "void glLighti(int light, int name, int v)", NULL, 0, glLighti) \
    X(glLightfv, "viip", "void glLightfv(int light, int name, const float *v)", NULL, 0, glLightfv) \
    X(glLightModelf, "vif", "void glLightModelf(int name, float v)", NULL, 0, glLightModelf) \
    X(glLightModeli, "vii", "void glLightModeli(int name, int v)", NULL, 0, glLightModeli) \
    X(glLightModelfv, "vip", "void glLightModelfv(int name, const float *v)", NULL, 0, glLightModelfv) \
    X(glMaterialf, "viif", "void glMaterialf(int face, int name, float v)", NULL, 0, glMaterialf) \
    X(glMateriali, "viii", "void glMateriali(int face, int name, int v)", NULL, 0, glMateriali) \
    X(glMaterialfv, "viip", "void glMaterialfv(int face, int name, const float *v)", NULL, 0, glMaterialfv) \
    X(glColorMaterial, "vii", "void glColorMaterial(int face, int mode)", NULL, 0, glColorMaterial) \
    X(glShadeModel, "vi", "void glShadeModel(int mode)", NULL, 0, glShadeModel) \
    X(glCullFace, "vi", "void glCullFace(int face)", NULL, 0, glCullFace) \
    X(glFrontFace, "vi", "void glFrontFace(int mode)", NULL, 0, glFrontFace) \
    X(glPolygonMode, "vii", "void glPolygonMode(int face, int mode)", NULL, 0, glPolygonMode) \
    X(glPolygonOffset, "vff", "void glPolygonOffset(float factor, float units)", NULL, 0, glPolygonOffset) \
    X(glLineWidth, "vf", "void glLineWidth(float pixels)", NULL, 0, glLineWidth) \
    X(glPointSize, "vf", "void glPointSize(float pixels)", NULL, 0, glPointSize) \
    X(glLineStipple, "viu", "void glLineStipple(int factor, unsigned pattern)", NULL, 0, glLineStipple) \
    X(glBlendFunc, "vii", "void glBlendFunc(int src, int dst)", NULL, 0, glBlendFunc) \
    X(glBlendEquation, "vi", "void glBlendEquation(int mode)", NULL, 0, glBlendEquation) \
    X(glAlphaFunc, "vif", "void glAlphaFunc(int func, float ref)", NULL, 0, glAlphaFunc) \
    X(glDepthFunc, "vi", "void glDepthFunc(int func)", NULL, 0, glDepthFunc) \
    X(glDepthMask, "vi", "void glDepthMask(int on)", NULL, 0, glDepthMask) \
    X(glColorMask, "viiii", "void glColorMask(int r, int g, int b, int a)", NULL, 0, glColorMask) \
    X(glScissor, "viiii", "void glScissor(int x, int y, int w, int h)", NULL, 0, glScissor) \
    X(glFogf, "vif", "void glFogf(int name, float v)", NULL, 0, glFogf) \
    X(glFogi, "vii", "void glFogi(int name, int v)", NULL, 0, glFogi) \
    X(glFogfv, "vip", "void glFogfv(int name, const float *v)", NULL, 0, glFogfv) \
    X(glPushAttrib, "vu", "void glPushAttrib(unsigned mask)", NULL, 0, glPushAttrib) \
    X(glPopAttrib, "v", "void glPopAttrib(void)", NULL, 0, glPopAttrib) \
    X(glGenLists, "ii", "int glGenLists(int count)", NULL, 0, glGenLists) \
    X(glNewList, "vii", "void glNewList(int list, int mode)", NULL, 0, glNewList) \
    X(glEndList, "v", "void glEndList(void)", NULL, 0, glEndList) \
    X(glCallList, "vi", "void glCallList(int list)", NULL, 0, glCallList) \
    X(glCallLists, "viiw", "void glCallLists(int n, int type, const void *names)", NULL, 0, glCallLists) \
    X(glListBase, "vi", "void glListBase(int base)", NULL, 0, glListBase) \
    X(glDeleteLists, "vii", "void glDeleteLists(int list, int count)", NULL, 0, glDeleteLists) \
    X(glIsList, "ii", "int glIsList(int list)", NULL, 0, glIsList) \
    X(glEnableClientState, "vi", "void glEnableClientState(int array)", NULL, 0, glEnableClientState) \
    X(glDisableClientState, "vi", "void glDisableClientState(int array)", NULL, 0, glDisableClientState) \
    X(glVertexPointer, "viiiw", "void glVertexPointer(int size, int type, int stride, const void *p)", NULL, 0, glVertexPointer) \
    X(glNormalPointer, "viiw", "void glNormalPointer(int type, int stride, const void *p)", NULL, 0, glNormalPointer) \
    X(glColorPointer, "viiiw", "void glColorPointer(int size, int type, int stride, const void *p)", NULL, 0, glColorPointer) \
    X(glTexCoordPointer, "viiiw", "void glTexCoordPointer(int size, int type, int stride, const void *p)", NULL, 0, glTexCoordPointer) \
    X(glArrayElement, "vi", "void glArrayElement(int i)", NULL, 0, glArrayElement) \
    X(glDrawArrays, "viii", "void glDrawArrays(int mode, int first, int count)", NULL, 0, glDrawArrays) \
    X(glDrawElements, "viiiw", "void glDrawElements(int mode, int count, int type, const void *indices)", NULL, 0, glDrawElements) \
    X(glGenTextures, "viw", "void glGenTextures(int n, unsigned *names)", NULL, 0, glGenTextures) \
    X(glDeleteTextures, "viw", "void glDeleteTextures(int n, const unsigned *names)", NULL, 0, glDeleteTextures) \
    X(glIsTexture, "iu", "int glIsTexture(unsigned name)", NULL, 0, glIsTexture) \
    X(glBindTexture, "viu", "void glBindTexture(int target, unsigned name)", NULL, 0, glBindTexture) \
    X(glTexParameteri, "viii", "void glTexParameteri(int target, int name, int v)", NULL, 0, glTexParameteri) \
    X(glTexParameterf, "viif", "void glTexParameterf(int target, int name, float v)", NULL, 0, glTexParameterf) \
    X(glTexParameterfv, "viip", "void glTexParameterfv(int target, int name, const float *v)", NULL, 0, glTexParameterfv) \
    X(glTexEnvi, "viii", "void glTexEnvi(int target, int name, int v)", NULL, 0, glTexEnvi) \
    X(glTexEnvf, "viif", "void glTexEnvf(int target, int name, float v)", NULL, 0, glTexEnvf) \
    X(glTexEnvfv, "viip", "void glTexEnvfv(int target, int name, const float *v)", NULL, 0, glTexEnvfv) \
    X(glTexGeni, "viii", "void glTexGeni(int coord, int name, int v)", NULL, 0, glTexGeni) \
    X(glTexGenf, "viif", "void glTexGenf(int coord, int name, float v)", NULL, 0, glTexGenf) \
    X(glTexGenfv, "viip", "void glTexGenfv(int coord, int name, const float *v)", NULL, 0, glTexGenfv) \
    X(glPixelStorei, "vii", "void glPixelStorei(int name, int v)", NULL, 0, glPixelStorei) \
    X(glTexImage2D, "viiiiiiiiw", "void glTexImage2D(int target, int level, int internal, int w, int h, int border, int format, int type, const void *pixels)", NULL, 0, glTexImage2D) \
    X(glTexSubImage2D, "viiiiiiiiw", "void glTexSubImage2D(int target, int level, int x, int y, int w, int h, int format, int type, const void *pixels)", NULL, 0, glTexSubImage2D) \
    X(glGenerateMipmap, "vi", "void glGenerateMipmap(int target)", NULL, 0, glGenerateMipmap) \
    X(gluBuild2DMipmaps, "iiiiiiiw", "int gluBuild2DMipmaps(int target, int internal, int w, int h, int format, int type, const void *pixels)", NULL, 0, gluBuild2DMipmaps) \
    X(glRasterPos2f, "vff", "void glRasterPos2f(float x, float y)", NULL, 0, glRasterPos2f) \
    X(glRasterPos2i, "vii", "void glRasterPos2i(int x, int y)", NULL, 0, glRasterPos2i) \
    X(glRasterPos3f, "vfff", "void glRasterPos3f(float x, float y, float z)", NULL, 0, glRasterPos3f) \
    X(glRasterPos3i, "viii", "void glRasterPos3i(int x, int y, int z)", NULL, 0, glRasterPos3i) \
    X(glWindowPos2i, "vii", "void glWindowPos2i(int x, int y)", NULL, 0, glWindowPos2i) \
    X(glWindowPos2f, "vff", "void glWindowPos2f(float x, float y)", NULL, 0, glWindowPos2f) \
    X(glGetFloatv, "viw", "void glGetFloatv(int name, float *v)", NULL, 0, glGetFloatv) \
    X(glGetDoublev, "viw", "void glGetDoublev(int name, double *v)", NULL, 0, glGetDoublev) \
    X(glGetIntegerv, "viw", "void glGetIntegerv(int name, int *v)", NULL, 0, glGetIntegerv) \
    X(glGetBooleanv, "viw", "void glGetBooleanv(int name, GLubyte *v)", NULL, 0, glGetBooleanv) \
    X(glGetError, "i", "int glGetError(void)", NULL, 0, glGetError) \
    X(glGetString, "si", "char *glGetString(int name)", NULL, 0, glGetString) \
    X(gluErrorString, "si", "char *gluErrorString(int error)", NULL, 0, gluErrorString) \
    X(glFlush, "v", "void glFlush(void)", NULL, 0, tgl_gl_nothing) \
    X(glFinish, "v", "void glFinish(void)", NULL, 0, tgl_gl_nothing) \
    X(glHint, "vii", "void glHint(int target, int mode)", NULL, 0, tgl_gl_nothing) \
    X(glEdgeFlag, "vi", "void glEdgeFlag(int on)", NULL, 0, tgl_gl_nothing) \
    X(glDrawBuffer, "vi", "void glDrawBuffer(int buffer)", NULL, 0, tgl_gl_nothing) \
    X(glReadBuffer, "vi", "void glReadBuffer(int buffer)", NULL, 0, tgl_gl_nothing)

#define TGL_GLUT_API(X) \
    X(glutInit, "vww", "void glutInit(int *argc, char **argv)", NULL, 0, glutInit) \
    X(glutInitDisplayMode, "vu", "void glutInitDisplayMode(unsigned mode)", NULL, 0, glutInitDisplayMode) \
    X(glutInitWindowSize, "vii", "void glutInitWindowSize(int w, int h)", NULL, 0, glutInitWindowSize) \
    X(glutInitWindowPosition, "vii", "void glutInitWindowPosition(int x, int y)", NULL, 0, tgl_gl_nothing) \
    X(glutCreateWindow, "is", "int glutCreateWindow(const char *title)", NULL, 0, glutCreateWindow) \
    X(glutDestroyWindow, "vi", "void glutDestroyWindow(int window)", NULL, 0, tgl_gl_nothing) \
    X(glutSetWindow, "vi", "void glutSetWindow(int window)", NULL, 0, tgl_gl_nothing) \
    X(glutGetWindow, "i", "int glutGetWindow(void)", NULL, 0, glutGetWindow) \
    X(glutSetWindowTitle, "vs", "void glutSetWindowTitle(const char *title)", NULL, 0, tgl_gl_nothing) \
    X(glutFullScreen, "v", "void glutFullScreen(void)", NULL, 0, glutFullScreen) \
    X(glutReshapeWindow, "vii", "void glutReshapeWindow(int w, int h)", NULL, 0, glutReshapeWindow) \
    X(glutPositionWindow, "vii", "void glutPositionWindow(int x, int y)", NULL, 0, tgl_gl_nothing) \
    X(glutDisplayFunc, "v0", "void glutDisplayFunc(void (*f)(void))", NULL, 0, glutDisplayFunc) \
    X(glutReshapeFunc, "v2", "void glutReshapeFunc(void (*f)(int w, int h))", NULL, 0, glutReshapeFunc) \
    X(glutKeyboardFunc, "v3", "void glutKeyboardFunc(void (*f)(unsigned char key, int x, int y))", NULL, 0, glutKeyboardFunc) \
    X(glutKeyboardUpFunc, "v3", "void glutKeyboardUpFunc(void (*f)(unsigned char key, int x, int y))", NULL, 0, glutKeyboardUpFunc) \
    X(glutSpecialFunc, "v3", "void glutSpecialFunc(void (*f)(int key, int x, int y))", NULL, 0, glutSpecialFunc) \
    X(glutSpecialUpFunc, "v3", "void glutSpecialUpFunc(void (*f)(int key, int x, int y))", NULL, 0, glutSpecialUpFunc) \
    X(glutIdleFunc, "v0", "void glutIdleFunc(void (*f)(void))", NULL, 0, glutIdleFunc) \
    X(glutTimerFunc, "vu1i", "void glutTimerFunc(unsigned ms, void (*f)(int value), int value)", NULL, 0, glutTimerFunc) \
    X(glutVisibilityFunc, "v1", "void glutVisibilityFunc(void (*f)(int state))", NULL, 0, glutVisibilityFunc) \
    X(glutMouseFunc, "v4", "void glutMouseFunc(void (*f)(int button, int state, int x, int y))", NULL, 0, tgl_gl_nothing) \
    X(glutMouseWheelFunc, "v4", "void glutMouseWheelFunc(void (*f)(int wheel, int direction, int x, int y))", NULL, 0, tgl_gl_nothing) \
    X(glutMotionFunc, "v2", "void glutMotionFunc(void (*f)(int x, int y))", NULL, 0, tgl_gl_nothing) \
    X(glutPassiveMotionFunc, "v2", "void glutPassiveMotionFunc(void (*f)(int x, int y))", NULL, 0, tgl_gl_nothing) \
    X(glutEntryFunc, "v1", "void glutEntryFunc(void (*f)(int state))", NULL, 0, tgl_gl_nothing) \
    X(glutCloseFunc, "v0", "void glutCloseFunc(void (*f)(void))", NULL, 0, tgl_gl_nothing) \
    X(glutPostRedisplay, "v", "void glutPostRedisplay(void)", NULL, 0, glutPostRedisplay) \
    X(glutPostWindowRedisplay, "vi", "void glutPostWindowRedisplay(int window)", NULL, 0, glutPostWindowRedisplay) \
    X(glutSwapBuffers, "v", "void glutSwapBuffers(void)", NULL, 0, tgl_gl_nothing) \
    X(glutMainLoop, "v", "void glutMainLoop(void)", NULL, 0, tgl_gl_nothing) \
    X(glutLeaveMainLoop, "v", "void glutLeaveMainLoop(void)", NULL, 0, glutLeaveMainLoop) \
    X(glutGet, "ii", "int glutGet(int what)", NULL, 0, glutGet) \
    X(glutGetModifiers, "i", "int glutGetModifiers(void)", NULL, 0, glutGetModifiers) \
    X(glutSetOption, "vii", "void glutSetOption(int what, int value)", NULL, 0, tgl_gl_nothing) \
    X(glutIgnoreKeyRepeat, "vi", "void glutIgnoreKeyRepeat(int on)", NULL, 0, tgl_gl_nothing) \
    X(glutSetKeyRepeat, "vi", "void glutSetKeyRepeat(int mode)", NULL, 0, tgl_gl_nothing) \
    X(glutSetCursor, "vi", "void glutSetCursor(int cursor)", NULL, 0, tgl_gl_nothing) \
    X(glutWarpPointer, "vii", "void glutWarpPointer(int x, int y)", NULL, 0, tgl_gl_nothing) \
    X(glutCreateMenu, "i1", "int glutCreateMenu(void (*f)(int value))", NULL, 0, glutCreateMenu) \
    X(glutDestroyMenu, "vi", "void glutDestroyMenu(int menu)", NULL, 0, tgl_gl_nothing) \
    X(glutSetMenu, "vi", "void glutSetMenu(int menu)", NULL, 0, tgl_gl_nothing) \
    X(glutAddMenuEntry, "vsi", "void glutAddMenuEntry(const char *text, int value)", NULL, 0, tgl_gl_nothing) \
    X(glutAddSubMenu, "vsi", "void glutAddSubMenu(const char *text, int menu)", NULL, 0, tgl_gl_nothing) \
    X(glutAttachMenu, "vi", "void glutAttachMenu(int button)", NULL, 0, tgl_gl_nothing) \
    X(glutDetachMenu, "vi", "void glutDetachMenu(int button)", NULL, 0, tgl_gl_nothing) \
    X(glutBitmapCharacter, "vwi", "void glutBitmapCharacter(void *font, int ch)", NULL, 0, glutBitmapCharacter) \
    X(glutBitmapString, "vws", "void glutBitmapString(void *font, const char *text)", NULL, 0, glutBitmapString) \
    X(glutBitmapWidth, "iwi", "int glutBitmapWidth(void *font, int ch)", NULL, 0, glutBitmapWidth) \
    X(glutBitmapLength, "iws", "int glutBitmapLength(void *font, const char *text)", NULL, 0, glutBitmapLength) \
    X(glutBitmapHeight, "iw", "int glutBitmapHeight(void *font)", NULL, 0, glutBitmapHeight) \
    X(glutStrokeCharacter, "vwi", "void glutStrokeCharacter(void *font, int ch)", NULL, 0, glutStrokeCharacter) \
    X(glutStrokeString, "vws", "void glutStrokeString(void *font, const char *text)", NULL, 0, glutStrokeString) \
    X(glutStrokeWidth, "iwi", "int glutStrokeWidth(void *font, int ch)", NULL, 0, glutStrokeWidth) \
    X(glutStrokeLength, "iws", "int glutStrokeLength(void *font, const char *text)", NULL, 0, glutStrokeLength) \
    X(glutSolidCube, "vf", "void glutSolidCube(double size)", NULL, 0, glutSolidCube) \
    X(glutWireCube, "vf", "void glutWireCube(double size)", NULL, 0, glutWireCube) \
    X(glutSolidSphere, "vfii", "void glutSolidSphere(double radius, int slices, int stacks)", NULL, 0, glutSolidSphere) \
    X(glutWireSphere, "vfii", "void glutWireSphere(double radius, int slices, int stacks)", NULL, 0, glutWireSphere) \
    X(glutSolidCone, "vffii", "void glutSolidCone(double base, double height, int slices, int stacks)", NULL, 0, glutSolidCone) \
    X(glutWireCone, "vffii", "void glutWireCone(double base, double height, int slices, int stacks)", NULL, 0, glutWireCone) \
    X(glutSolidCylinder, "vffii", "void glutSolidCylinder(double radius, double height, int slices, int stacks)", NULL, 0, glutSolidCylinder) \
    X(glutWireCylinder, "vffii", "void glutWireCylinder(double radius, double height, int slices, int stacks)", NULL, 0, glutWireCylinder) \
    X(glutSolidTorus, "vffii", "void glutSolidTorus(double inner, double outer, int sides, int rings)", NULL, 0, glutSolidTorus) \
    X(glutWireTorus, "vffii", "void glutWireTorus(double inner, double outer, int sides, int rings)", NULL, 0, glutWireTorus) \
    X(glutSolidTeapot, "vf", "void glutSolidTeapot(double size)", NULL, 0, glutSolidTeapot) \
    X(glutWireTeapot, "vf", "void glutWireTeapot(double size)", NULL, 0, glutWireTeapot) \
    X(glutSolidTetrahedron, "v", "void glutSolidTetrahedron(void)", NULL, 0, glutSolidTetrahedron) \
    X(glutWireTetrahedron, "v", "void glutWireTetrahedron(void)", NULL, 0, glutWireTetrahedron) \
    X(glutSolidOctahedron, "v", "void glutSolidOctahedron(void)", NULL, 0, glutSolidOctahedron) \
    X(glutWireOctahedron, "v", "void glutWireOctahedron(void)", NULL, 0, glutWireOctahedron) \
    X(glutSolidDodecahedron, "v", "void glutSolidDodecahedron(void)", NULL, 0, glutSolidDodecahedron) \
    X(glutWireDodecahedron, "v", "void glutWireDodecahedron(void)", NULL, 0, glutWireDodecahedron) \
    X(glutSolidIcosahedron, "v", "void glutSolidIcosahedron(void)", NULL, 0, glutSolidIcosahedron) \
    X(glutWireIcosahedron, "v", "void glutWireIcosahedron(void)", NULL, 0, glutWireIcosahedron) \
    X(gluNewQuadric, "w", "GLUquadric *gluNewQuadric(void)", NULL, 0, gluNewQuadric) \
    X(gluDeleteQuadric, "vw", "void gluDeleteQuadric(GLUquadric *q)", NULL, 0, tgl_gl_nothing) \
    X(gluQuadricDrawStyle, "vwi", "void gluQuadricDrawStyle(GLUquadric *q, int style)", NULL, 0, gluQuadricDrawStyle) \
    X(gluQuadricNormals, "vwi", "void gluQuadricNormals(GLUquadric *q, int normals)", NULL, 0, gluQuadricNormals) \
    X(gluQuadricOrientation, "vwi", "void gluQuadricOrientation(GLUquadric *q, int side)", NULL, 0, gluQuadricOrientation) \
    X(gluQuadricTexture, "vwi", "void gluQuadricTexture(GLUquadric *q, int on)", NULL, 0, gluQuadricTexture) \
    X(gluSphere, "vwfii", "void gluSphere(GLUquadric *q, double radius, int slices, int stacks)", NULL, 0, gluSphere) \
    X(gluCylinder, "vwfffii", "void gluCylinder(GLUquadric *q, double base, double top, double height, int slices, int stacks)", NULL, 0, gluCylinder) \
    X(gluDisk, "vwffii", "void gluDisk(GLUquadric *q, double inner, double outer, int slices, int loops)", NULL, 0, gluDisk) \
    X(gluPartialDisk, "vwffiiff", "void gluPartialDisk(GLUquadric *q, double inner, double outer, int slices, int loops, double start, double sweep)", NULL, 0, gluPartialDisk)
