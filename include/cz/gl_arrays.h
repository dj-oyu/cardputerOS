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
#define GL_MAP_READ_BIT                         0x0001
#define GL_MAP_WRITE_BIT                        0x0002
#define GL_MAP_INVALIDATE_RANGE_BIT             0x0004
#define GL_MAP_INVALIDATE_BUFFER_BIT            0x0008
#define GL_MAP_FLUSH_EXPLICIT_BIT               0x0010
#define GL_MAP_UNSYNCHRONIZED_BIT               0x0020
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
/* Direct maps. Write hints allow discarding old bytes. The driver may
 * still wait for an earlier reader. Flush offsets are map-relative. */
void *glMapBufferRange(int target, ptrdiff_t offset, ptrdiff_t length, unsigned access);
void glFlushMappedBufferRange(int target, ptrdiff_t offset, ptrdiff_t length);
bool glUnmapBuffer(int target);
void glBufferSubData(int target, ptrdiff_t offset, ptrdiff_t size, const void *data);
void glDeleteBuffers(int n, const u32 *buffers);
void glVertexAttrib4f(u32 index, float x, float y, float z, float w);
void glVertexAttribPointer(u32 index, int size, int type, bool normalized,
                           int stride, const void *pointer);
void glEnableVertexAttribArray(u32 index);
void glDisableVertexAttribArray(u32 index);
void glBindBufferBase(int target, u32 index, u32 buffer);
void glGetBufferSubData(int target, ptrdiff_t offset, ptrdiff_t size, void *data);

#define GL_VERTEX_ARRAY_BINDING                 0x85B5
#define GL_VERTEX_ATTRIB_ARRAY_DIVISOR          0x88FE
void glGenVertexArrays(int n, u32 *arrays);
void glBindVertexArray(u32 array);
void glDeleteVertexArrays(int n, const u32 *arrays);
bool glIsVertexArray(u32 array);
void glVertexAttribDivisor(u32 index, u32 divisor);
void glDrawArraysInstanced(int mode, int first, int count, int instances);
void glMultiDrawElements(int mode, const int *counts, int type,
                         const void *const *indices, int drawcount);
void glDrawElementsInstanced(int mode, int count, int type, const void *indices, int instances);

#define GL_VERTEX_ARRAY_BINDING_OES GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ATTRIB_ARRAY_DIVISOR_ANGLE GL_VERTEX_ATTRIB_ARRAY_DIVISOR
#define glGenVertexArraysOES glGenVertexArrays
#define glBindVertexArrayOES glBindVertexArray
#define glDeleteVertexArraysOES glDeleteVertexArrays
#define glIsVertexArrayOES glIsVertexArray
#define glVertexAttribDivisorANGLE glVertexAttribDivisor
#define glDrawArraysInstancedANGLE glDrawArraysInstanced
#define glDrawElementsInstancedANGLE glDrawElementsInstanced
