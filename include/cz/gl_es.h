#pragma once
/* ES 3 subset. Query limits before choosing attachment and binding counts. */
#define GL_TEXTURE_3D 0x806F
#define GL_TEXTURE_2D_ARRAY 0x8C1A
#define GL_TEXTURE_BINDING_3D 0x806A
#define GL_TEXTURE_BINDING_2D_ARRAY 0x8C1D
#define GL_MAX_3D_TEXTURE_SIZE 0x8073
#define GL_MAX_ARRAY_TEXTURE_LAYERS 0x88FF
#define GL_TEXTURE_WRAP_R 0x8072
#define GL_RGB8 0x8051
#define GL_TEXTURE_IMMUTABLE_FORMAT 0x912F
#define GL_TEXTURE_IMMUTABLE_LEVELS 0x82DF
#define GL_SAMPLER_BINDING 0x8919
#define GL_SAMPLER_3D 0x8B5F
#define GL_SAMPLER_2D_ARRAY 0x8DC1
#define GL_DRAW_BUFFER0 0x8825
#define GL_MAX_DRAW_BUFFERS 0x8824
#define GL_MAX_COLOR_ATTACHMENTS 0x8CDF
#define GL_UNIFORM_BUFFER 0x8A11
#define GL_UNIFORM_BUFFER_START 0x8A29
#define GL_UNIFORM_BUFFER_SIZE 0x8A2A
#define GL_TRANSFORM_FEEDBACK_BUFFER_START 0x8C84
#define GL_TRANSFORM_FEEDBACK_BUFFER_SIZE 0x8C85
#define GL_TRANSFORM_FEEDBACK_VARYINGS 0x8C83
#define GL_TRANSFORM_FEEDBACK_BUFFER_MODE 0x8C7F
#define GL_UNIFORM_BUFFER_BINDING 0x8A28
#define GL_MAX_UNIFORM_BUFFER_BINDINGS 0x8A2F
#define GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT 0x8A34
#define GL_ACTIVE_UNIFORM_BLOCKS 0x8A36
#define GL_INVALID_INDEX 0xffffffffu
#define GL_UNSIGNED_INT_VEC2 0x8DC6
#define GL_UNSIGNED_INT_VEC3 0x8DC7
#define GL_UNSIGNED_INT_VEC4 0x8DC8
#define GL_RASTERIZER_DISCARD 0x8C89
#define GL_TRANSFORM_FEEDBACK 0x8E22
#define GL_TRANSFORM_FEEDBACK_BINDING 0x8E25
#define GL_TRANSFORM_FEEDBACK_ACTIVE 0x8E24
#define GL_TRANSFORM_FEEDBACK_PAUSED 0x8E23
#define GL_TRANSFORM_FEEDBACK_BUFFER 0x8C8E
#define GL_TRANSFORM_FEEDBACK_BUFFER_BINDING 0x8C8F
#define GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS 0x8C8B
#define GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS 0x8C80
#define GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS 0x8C8A
#define GL_INTERLEAVED_ATTRIBS 0x8C8C
#define GL_SEPARATE_ATTRIBS 0x8C8D

void glTexStorage2D(int target, int levels, int format, int w, int h);
void glTexStorage3D(int target, int levels, int format, int w, int h, int depth);
void glTexImage3D(int target, int level, int internalformat, int w, int h, int depth,
                  int border, int format, int type, const void *pixels);
void glTexSubImage3D(int target, int level, int x, int y, int z, int w, int h, int depth,
                     int format, int type, const void *pixels);
void glGenSamplers(int n, unsigned *names);
void glDeleteSamplers(int n, const unsigned *names);
bool glIsSampler(unsigned name);
void glBindSampler(unsigned unit, unsigned name);
void glSamplerParameteri(unsigned name, int pname, int value);
void glSamplerParameterf(unsigned name, int pname, float value);
void glGetSamplerParameteriv(unsigned name, int pname, int *value);
void glGetSamplerParameterfv(unsigned name, int pname, float *value);
void glDrawBuffers(int count, const int *buffers);
void glGetIntegeri_v(int target, unsigned index, int *value);
void glGetTransformFeedbackVarying(unsigned program, unsigned index, int size, int *length,
                                   int *count, unsigned *type, char *name);
void glBindBufferRange(int target, unsigned index, unsigned name, ptrdiff_t offset, ptrdiff_t size);
unsigned glGetUniformBlockIndex(unsigned program, const char *name);
void glUniformBlockBinding(unsigned program, unsigned block, unsigned binding);
void glUniform1ui(int loc, unsigned x);
void glUniform1uiv(int loc, int count, const unsigned *value);
void glUniform2ui(int loc, unsigned x, unsigned y);
void glUniform2uiv(int loc, int count, const unsigned *value);
void glUniform3ui(int loc, unsigned x, unsigned y, unsigned z);
void glUniform3uiv(int loc, int count, const unsigned *value);
void glUniform4ui(int loc, unsigned x, unsigned y, unsigned z, unsigned w);
void glUniform4uiv(int loc, int count, const unsigned *value);
void glGetUniformuiv(unsigned id, int loc, unsigned *value);
void glGenTransformFeedbacks(int n, unsigned *names);
void glDeleteTransformFeedbacks(int n, const unsigned *names);
bool glIsTransformFeedback(unsigned name);
void glBindTransformFeedback(int target, unsigned name);
void glTransformFeedbackVaryings(unsigned program, int count, const char *const *names, int mode);
void glBeginTransformFeedback(int mode);
void glPauseTransformFeedback(void);
void glResumeTransformFeedback(void);
void glEndTransformFeedback(void);
