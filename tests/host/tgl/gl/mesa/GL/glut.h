/* OpenGL from the system, GLU and GLUT from ref.c. */
#pragma once
#define GL_GLEXT_PROTOTYPES
#include </usr/include/GL/gl.h>
#include </usr/include/GL/glext.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "names.h"
#define main sketch_main
#define rand ref_rand
#define srand ref_srand
#define glViewport ref_viewport
#define glScissor ref_scissor
#define glEnable ref_enable
void ref_enable(GLenum cap), ref_viewport(int x, int y, int w, int h), ref_scissor(int x, int y, int w, int h);
int ref_rand(void);
void ref_srand(unsigned s);
