#pragma once

enum { ARR_POSITION, ARR_NORMAL, ARR_COLOR, ARR_TEX, ARR_FIXED_COUNT };
enum { ARR_ATTRIBUTES = 8, ARR_SSBO = 8, ARR_BUFFERS = 128 };

typedef struct {
    u32 name;
    cz_gl_ctx_t *owner;
    u8 *bytes;
    u8 *guarded_base;
    bool quarantined;
    size_t length;
} gl_buffer_t;

typedef struct {
    gl_buffer_t *buffer;
    uintptr_t pointer;
    int type, components;
    size_t stride;
    bool normalized, enabled;
} gl_array_source_t;

typedef struct {
    float current[ARR_ATTRIBUTES][4];
    gl_buffer_t pool[ARR_BUFFERS];
    gl_buffer_t *vertex, *element, *storage, *base[ARR_SSBO];
    gl_array_source_t fixed[ARR_FIXED_COUNT], attrib[ARR_ATTRIBUTES];
} gl_arrays_t;

static void arrays_init(cz_gl_ctx_t *c);
static void arrays_destroy(cz_gl_ctx_t *c);
static gl_array_source_t *arrays_fixed(int cap);
static bool arrays_get(int pname, int *out);
static bool arrays_ssbo(unsigned index, void **data, size_t *size);
static bool arrays_attrib(unsigned index, unsigned element, float out[4]);
