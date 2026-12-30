/* Included by cz/gl.h. Bounded GLSL ES subset. Check compile and link logs
 * before use. Dispatch is synchronous, with a CPU path for small jobs. */
#pragma once
#include <cz/types.h>

#define GL_VERTEX_SHADER                    0x8B31
#define GL_FRAGMENT_SHADER                  0x8B30
#define GL_COMPUTE_SHADER                   0x91B9
#define GL_SHADER_TYPE                      0x8B4F
#define GL_DELETE_STATUS                    0x8B80
#define GL_COMPILE_STATUS                   0x8B81
#define GL_LINK_STATUS                      0x8B82
#define GL_INFO_LOG_LENGTH                  0x8B84
#define GL_ATTACHED_SHADERS                 0x8B85
#define GL_MAX_VERTEX_UNIFORM_VECTORS       0x8DFB
#define GL_MAX_FRAGMENT_UNIFORM_VECTORS     0x8DFD
#define GL_ACTIVE_UNIFORMS                  0x8B86
#define GL_SHADER_SOURCE_LENGTH             0x8B88
#define GL_ACTIVE_ATTRIBUTES                0x8B89
#define GL_CURRENT_PROGRAM                  0x8B8D
#define GL_COMPUTE_WORK_GROUP_SIZE          0x8267
#define GL_BUFFER_UPDATE_BARRIER_BIT        0x00000200
#define GL_SHADER_STORAGE_BARRIER_BIT       0x00002000
#define GL_ALL_BARRIER_BITS                 0xffffffffu

#define GL_VALIDATE_STATUS                  0x8B83
#define GL_ACTIVE_UNIFORM_MAX_LENGTH        0x8B87
#define GL_ACTIVE_ATTRIBUTE_MAX_LENGTH      0x8B8A
#define GL_FLOAT_VEC2                       0x8B50
#define GL_FLOAT_VEC3                       0x8B51
#define GL_FLOAT_VEC4                       0x8B52
#define GL_INT_VEC2                         0x8B53
#define GL_INT_VEC3                         0x8B54
#define GL_INT_VEC4                         0x8B55
#define GL_BOOL                             0x8B56
#define GL_BOOL_VEC2                        0x8B57
#define GL_BOOL_VEC3                        0x8B58
#define GL_BOOL_VEC4                        0x8B59
#define GL_FLOAT_MAT2                       0x8B5A
#define GL_FLOAT_MAT3                       0x8B5B
#define GL_FLOAT_MAT4                       0x8B5C
#define GL_SAMPLER_CUBE                     0x8B60
#define GL_SAMPLER_2D                       0x8B5E
#define GL_LOW_FLOAT                        0x8DF0
#define GL_MEDIUM_FLOAT                     0x8DF1
#define GL_HIGH_FLOAT                       0x8DF2
#define GL_LOW_INT                          0x8DF3
#define GL_MEDIUM_INT                       0x8DF4
#define GL_HIGH_INT                         0x8DF5
#define GL_MAX_SHADER_COMPILER_THREADS_KHR  0x91B0
#define GL_COMPLETION_STATUS_KHR            0x91B1

/* Zero (default) compiles synchronously. Positive hints request one
 * shared cooperative compiler, with inline fallback under memory pressure. */
void glMaxShaderCompilerThreadsKHR(unsigned count);
void glGetShaderPrecisionFormat(int stage, int precisiontype, int range[2], int *precision);
void glGetActiveUniform(unsigned program, unsigned index, int size, int *length,
                        int *count, unsigned *type, char *name);
void glGetActiveAttrib(unsigned program, unsigned index, int size, int *length,
                       int *count, unsigned *type, char *name);
void glDetachShader(unsigned program, unsigned shader);
void glValidateProgram(unsigned program);
void glUniform1fv(int location, int count, const float *value);
void glUniform2fv(int location, int count, const float *value);
void glUniform3fv(int location, int count, const float *value);
void glUniform1iv(int location, int count, const int *value);
void glUniform2iv(int location, int count, const int *value);
void glUniform3iv(int location, int count, const int *value);
void glUniform4iv(int location, int count, const int *value);
void glUniform2i(int location, int x, int y);
void glUniform3i(int location, int x, int y, int z);
void glUniform4i(int location, int x, int y, int z, int w);
void glUniformMatrix2fv(int location, int count, int transpose, const float *value);
void glGetUniformfv(unsigned program, int location, float *value);
void glGetUniformiv(unsigned program, int location, int *value);
void glUniform3f(int location, float x, float y, float z);
void glUniform4f(int location, float x, float y, float z, float w);
void glUniformMatrix3fv(int location, int count, int transpose, const float *value);

unsigned glCreateShader(int type);
void glShaderSource(unsigned shader, int count, const char *const *src, const int *length);
void glCompileShader(unsigned shader);
void glGetShaderiv(unsigned shader, int pname, int *out);
void glGetShaderInfoLog(unsigned shader, int size, int *length, char *out);
void glDeleteShader(unsigned shader);
unsigned glCreateProgram(void);
void glAttachShader(unsigned program, unsigned shader);
void glBindAttribLocation(unsigned program, unsigned index, const char *name);
void glLinkProgram(unsigned program);
void glGetProgramiv(unsigned program, int pname, int *out);
void glGetProgramInfoLog(unsigned program, int size, int *length, char *out);
void glUseProgram(unsigned program);
void glDeleteProgram(unsigned program);
int glGetAttribLocation(unsigned program, const char *name);
int glGetUniformLocation(unsigned program, const char *name);
void glUniform1f(int location, float x);
void glUniform1i(int location, int x);
void glUniform2f(int location, float x, float y);
void glUniform4fv(int location, int count, const float *value);
void glUniformMatrix4fv(int location, int count, int transpose, const float *value);
void glDispatchCompute(unsigned x, unsigned y, unsigned z);
void glMemoryBarrier(unsigned barriers);
