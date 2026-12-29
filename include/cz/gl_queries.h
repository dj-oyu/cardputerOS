/* Programmable profile queries and ES 2 convenience entry points. */
#pragma once
#include <cz/types.h>

#define GL_BUFFER_SIZE                                    0x8764
#define GL_BUFFER_USAGE                                   0x8765
#define GL_BUFFER_MAPPED                                  0x88BC
#define GL_BUFFER_ACCESS_FLAGS                            0x911F
#define GL_BUFFER_MAP_LENGTH                              0x9120
#define GL_BUFFER_MAP_OFFSET                              0x9121
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED                    0x8622
#define GL_VERTEX_ATTRIB_ARRAY_SIZE                       0x8623
#define GL_VERTEX_ATTRIB_ARRAY_STRIDE                     0x8624
#define GL_VERTEX_ATTRIB_ARRAY_TYPE                       0x8625
#define GL_CURRENT_VERTEX_ATTRIB                          0x8626
#define GL_VERTEX_ATTRIB_ARRAY_POINTER                    0x8645
#define GL_VERTEX_ATTRIB_ARRAY_NORMALIZED                 0x886A
#define GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING             0x889F
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE             0x8CD0
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME             0x8CD1
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL           0x8CD2
#define GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE   0x8CD3
#define GL_RGBA4                                          0x8056
#define GL_RENDERBUFFER_WIDTH                             0x8D42
#define GL_RENDERBUFFER_HEIGHT                            0x8D43
#define GL_RENDERBUFFER_INTERNAL_FORMAT                   0x8D44
#define GL_RENDERBUFFER_RED_SIZE                          0x8D50
#define GL_RENDERBUFFER_GREEN_SIZE                        0x8D51
#define GL_RENDERBUFFER_BLUE_SIZE                         0x8D52
#define GL_RENDERBUFFER_ALPHA_SIZE                        0x8D53
#define GL_RENDERBUFFER_DEPTH_SIZE                        0x8D54
#define GL_RENDERBUFFER_STENCIL_SIZE                      0x8D55
#define GL_DONT_CARE                                      0x1100
#define GL_FASTEST                                        0x1101
#define GL_NICEST                                         0x1102
#define GL_GENERATE_MIPMAP_HINT                           0x8192
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS                 0x86A2
#define GL_COMPRESSED_TEXTURE_FORMATS                     0x86A3

void glGetBooleanv(int pname, bool *out);
void glGetBufferParameteriv(int target, int pname, int *out);
void glGetFramebufferAttachmentParameteriv(int target, int attachment, int pname, int *out);
void glGetRenderbufferParameteriv(int target, int pname, int *out);
void glGetTexParameteriv(int target, int pname, int *out);
void glGetTexParameterfv(int target, int pname, float *out);
void glGetVertexAttribfv(unsigned index, int pname, float *out);
void glGetVertexAttribiv(unsigned index, int pname, int *out);
void glGetVertexAttribPointerv(unsigned index, int pname, void **out);
void glGetAttachedShaders(unsigned program, int max_count, int *count, unsigned *shaders);
void glGetShaderSource(unsigned shader, int size, int *length, char *source);

bool glIsBuffer(unsigned name);
bool glIsFramebuffer(unsigned name);
bool glIsProgram(unsigned name);
bool glIsRenderbuffer(unsigned name);
bool glIsShader(unsigned name);
bool glIsTexture(unsigned name);

void glVertexAttrib1f(unsigned index, float x);
void glVertexAttrib2f(unsigned index, float x, float y);
void glVertexAttrib3f(unsigned index, float x, float y, float z);
void glVertexAttrib4Nub(unsigned index, u8 x, u8 y, u8 z, u8 w);
void glVertexAttrib1fv(unsigned index, const float *v);
void glVertexAttrib2fv(unsigned index, const float *v);
void glVertexAttrib3fv(unsigned index, const float *v);
void glVertexAttrib4fv(unsigned index, const float *v);
void glTexParameterf(int target, int pname, float value);
void glHint(int target, int mode);
void glCompressedTexImage2D(int target, int level, int internalformat, int w, int h,
                            int border, int image_size, const void *data);
void glCompressedTexSubImage2D(int target, int level, int x, int y, int w, int h,
                               int format, int image_size, const void *data);
