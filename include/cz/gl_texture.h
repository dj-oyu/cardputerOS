/* TinyGL 2D textures, pixel transfer and offscreen targets. Included by cz/gl.h. */
#pragma once
#define GL_RED                                   0x1903
#define GL_RG                                    0x8227
#define GL_R8                                    0x8229
#define GL_RG8                                   0x822B
#define GL_R16F                                  0x822D
#define GL_R32F                                  0x822E
#define GL_RG16F                                 0x822F
#define GL_RG32F                                 0x8230
#define GL_TEXTURE_MIN_LOD                       0x813A
#define GL_TEXTURE_MAX_LOD                       0x813B
#define GL_TEXTURE_BASE_LEVEL                    0x813C
#define GL_TEXTURE_MAX_LEVEL                     0x813D
#define GL_TEXTURE_COMPARE_MODE                  0x884C
#define GL_TEXTURE_COMPARE_FUNC                  0x884D
#define GL_COMPARE_REF_TO_TEXTURE                0x884E
#define GL_TEXTURE_2D                            0x0DE1
#define GL_TEXTURE_CUBE_MAP                      0x8513
#define GL_TEXTURE_BINDING_CUBE_MAP              0x8514
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X           0x8515
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_X           0x8516
#define GL_TEXTURE_CUBE_MAP_POSITIVE_Y           0x8517
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Y           0x8518
#define GL_TEXTURE_CUBE_MAP_POSITIVE_Z           0x8519
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Z           0x851A
#define GL_MAX_CUBE_MAP_TEXTURE_SIZE             0x851C
#define GL_TEXTURE_BINDING_2D                    0x8069
#define GL_TEXTURE_ENV                           0x2300
#define GL_TEXTURE_ENV_MODE                      0x2200
#define GL_MODULATE                              0x2100
#define GL_REPLACE                               0x1E01
#define GL_ALPHA_BITS                            0x0D55
#define GL_ALPHA                                 0x1906
#define GL_SRGB8                                 0x8C41
#define GL_SRGB8_ALPHA8                          0x8C43
#define GL_RGBA8                                 0x8058
#define GL_LUMINANCE                             0x1909
#define GL_LUMINANCE_ALPHA                       0x190A
#define GL_HALF_FLOAT_OES                        0x8D61
#define GL_HALF_FLOAT                            0x140B
#define GL_RGB16F                                0x881B
#define GL_RGBA16F                               0x881A
#define GL_RGB32F                                0x8815
#define GL_RGBA32F                               0x8814
#define GL_RGB                                   0x1907
#define GL_RGBA                                  0x1908
#define GL_UNSIGNED_SHORT_5_6_5                  0x8363
#define GL_PACK_ALIGNMENT                        0x0D05
#define GL_UNPACK_ROW_LENGTH                     0x0CF2
#define GL_UNPACK_SKIP_ROWS                      0x0CF3
#define GL_UNPACK_SKIP_PIXELS                    0x0CF4
#define GL_UNPACK_ALIGNMENT                      0x0CF5
#define GL_TEXTURE_MAG_FILTER                    0x2800
#define GL_TEXTURE_MIN_FILTER                    0x2801
#define GL_TEXTURE_WRAP_S                        0x2802
#define GL_TEXTURE_WRAP_T                        0x2803
#define GL_NEAREST                               0x2600
#define GL_LINEAR                                0x2601
#define GL_NEAREST_MIPMAP_NEAREST                0x2700
#define GL_LINEAR_MIPMAP_NEAREST                 0x2701
#define GL_NEAREST_MIPMAP_LINEAR                 0x2702
#define GL_LINEAR_MIPMAP_LINEAR                  0x2703
#define GL_REPEAT                                0x2901
#define GL_CLAMP_TO_EDGE                         0x812F
#define GL_MIRRORED_REPEAT                       0x8370
#define GL_ACTIVE_TEXTURE                        0x84E0
#define GL_TEXTURE0                              0x84C0
#define GL_TEXTURE1                              0x84C1
#define GL_TEXTURE2                              0x84C2
#define GL_TEXTURE3                              0x84C3
#define GL_TEXTURE4                              0x84C4
#define GL_TEXTURE5                              0x84C5
#define GL_TEXTURE6                              0x84C6
#define GL_TEXTURE7                              0x84C7
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS      0x8B4D
#define GL_MAX_TEXTURE_UNITS                     0x84E2
#define GL_MAX_TEXTURE_IMAGE_UNITS               0x8872
#define GL_MAX_TEXTURE_SIZE                      0x0D33
#define GL_FRAMEBUFFER                           0x8D40
#define GL_RENDERBUFFER                          0x8D41
#define GL_FRAMEBUFFER_BINDING                   0x8CA6
#define GL_RENDERBUFFER_BINDING                  0x8CA7
#define GL_COLOR_ATTACHMENT0                     0x8CE0
#define GL_DEPTH_STENCIL                         0x84F9
#define GL_DEPTH24_STENCIL8                      0x88F0
#define GL_DEPTH_STENCIL_ATTACHMENT              0x821A
#define GL_DEPTH_ATTACHMENT                      0x8D00
#define GL_STENCIL_INDEX8                        0x8D48
#define GL_STENCIL_ATTACHMENT                    0x8D20
#define GL_DEPTH_COMPONENT16                     0x81A5
#define GL_RGB565                                0x8D62
#define GL_MAX_RENDERBUFFER_SIZE                 0x84E8
#define GL_FRAMEBUFFER_COMPLETE                  0x8CD5
#define GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT     0x8CD6
#define GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT 0x8CD7
#define GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS     0x8CD9
#define GL_FRAMEBUFFER_UNSUPPORTED               0x8CDD

/* Transfer rows start at the lower left. Read RGB or RGBA with
 * UNSIGNED_BYTE, or RGB with UNSIGNED_SHORT_5_6_5. Uploads additionally
 * support RED/RG, half/full floats and single-byte GL_ALPHA. Client
 * pointers must cover pixel-store skips and row padding. */
void glPixelStorei(int pname, int value);
void glReadPixels(int x, int y, int w, int h, int format, int type, void *pixels);
void glGenTextures(int n, unsigned *names);
void glDeleteTextures(int n, const unsigned *names);
void glActiveTexture(int unit);
void glBindTexture(int target, unsigned name);
void glTexParameteri(int target, int pname, int value);
void glTexParameteriv(int target, int pname, const int *values);
void glTexParameterfv(int target, int pname, const float *values);
void glSamplerParameteriv(unsigned name, int pname, const int *values);
void glSamplerParameterfv(unsigned name, int pname, const float *values);
void glTexEnvi(int target, int pname, int value);
void glTexCoord4f(float s, float t, float r, float q);
void glTexCoord2f(float s, float t);
void glTexCoord2fv(const float *v);
void glTexImage2D(int target, int level, int internalformat, int w, int h,
                  int border, int format, int type, const void *pixels);
void glTexSubImage2D(int target, int level, int x, int y, int w, int h,
                     int format, int type, const void *pixels);
/* Copy directly from the current color buffer, ignoring pixel-store state. */
void glCopyTexImage2D(int target, int level, int internalformat, int x, int y,
                      int w, int h, int border);
void glCopyTexSubImage2D(int target, int level, int xoffset, int yoffset,
                         int x, int y, int w, int h);
void glGenerateMipmap(int target);

/* Offscreen RGBA targets preserve all eight bits per channel using
 * the RGB565 surface plus two side planes. RGB targets read back as opaque.
 * Depth and stencil state is indexed by renderbuffer name. */
void glGenFramebuffers(int n, unsigned *names);
void glDeleteFramebuffers(int n, const unsigned *names);
void glBindFramebuffer(int target, unsigned name);
void glFramebufferTexture2D(int target, int attachment, int textarget, unsigned name, int level);
int  glCheckFramebufferStatus(int target);
void glGenRenderbuffers(int n, unsigned *names);
void glDeleteRenderbuffers(int n, const unsigned *names);
void glBindRenderbuffer(int target, unsigned name);
void glRenderbufferStorage(int target, int format, int w, int h);
void glFramebufferRenderbuffer(int target, int attachment, int rbtarget, unsigned name);
