/* OpenGL client arrays, buffer objects and generic attributes. */
#pragma once
#include <cz/types.h>

#define GL_VERTEX_ARRAY                         0x8074
#define GL_NORMAL_ARRAY                         0x8075
#define GL_COLOR_ARRAY                          0x8076
#define GL_TEXTURE_COORD_ARRAY                  0x8078
#define GL_ARRAY_BUFFER                         0x8892
#define GL_ELEMENT_ARRAY_BUFFER                 0x8893
#define GL_ARRAY_BUFFER_BINDING                 0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING         0x8895
#define GL_SHADER_STORAGE_BUFFER                0x90D2
#define GL_SHADER_STORAGE_BUFFER_BINDING        0x90D3
#define GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS   0x90DD
#define GL_MAX_VERTEX_ATTRIBS                   0x8869
#define GL_STREAM_DRAW                          0x88E0
#define GL_STREAM_READ                          0x88E1
#define GL_STREAM_COPY                          0x88E2
#define GL_STATIC_DRAW                          0x88E4
#define GL_STATIC_READ                          0x88E5
#define GL_STATIC_COPY                          0x88E6
#define GL_DYNAMIC_DRAW                         0x88E8
#define GL_DYNAMIC_READ                         0x88E9
#define GL_DYNAMIC_COPY                         0x88EA

/* Pointer calls capture the current ARRAY_BUFFER. With a buffer bound the
 * pointer is a byte offset. Otherwise the caller owns the memory and must
 * keep every indexed element readable until the draw returns. */
void glEnableClientState(int array);
void glDisableClientState(int array);
void glVertexPointer(int size, int type, int stride, const void *pointer);
void glNormalPointer(int type, int stride, const void *pointer);
void glColorPointer(int size, int type, int stride, const void *pointer);
void glTexCoordPointer(int size, int type, int stride, const void *pointer);
void glDrawArrays(int mode, int first, int count);
void glDrawElements(int mode, int count, int type, const void *indices);

void glGenBuffers(int n, u32 *buffers);
void glBindBuffer(int target, u32 buffer);
void glBufferData(int target, ptrdiff_t size, const void *data, int usage);
void glBufferSubData(int target, ptrdiff_t offset, ptrdiff_t size, const void *data);
void glDeleteBuffers(int n, const u32 *buffers);
void glVertexAttrib4f(u32 index, float x, float y, float z, float w);
void glVertexAttribPointer(u32 index, int size, int type, bool normalized,
                           int stride, const void *pointer);
void glEnableVertexAttribArray(u32 index);
void glDisableVertexAttribArray(u32 index);
void glBindBufferBase(int target, u32 index, u32 buffer);
void glGetBufferSubData(int target, ptrdiff_t offset, ptrdiff_t size, void *data);
