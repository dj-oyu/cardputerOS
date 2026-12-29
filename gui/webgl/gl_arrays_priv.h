#pragma once

enum { ARR_POSITION, ARR_NORMAL, ARR_COLOR, ARR_TEX, ARR_FIXED_COUNT };
enum { ARR_ATTRIBUTES = 8, ARR_SSBO = 8, ARR_BUFFERS = 128, ARR_VAOS = 64 };

typedef struct {
    u32 name;
    cz_gl_ctx_t *owner;
    u8 *bytes;
    u8 *guarded_base;
    bool quarantined, bound, deleted, mapped, shared;
    u8 map_access;
    int usage;
    unsigned vao_refs;
    u32 map_offset, map_length; /* bounded by GL_PAYLOAD_LIMIT */
    size_t length;
} gl_buffer_t;

typedef struct {
    gl_buffer_t *buffer;
    uintptr_t pointer;
    int type, components, requested_stride;
    u32 divisor;
    size_t stride;
    bool normalized, enabled;
} gl_array_source_t;

typedef struct {
    gl_array_source_t fixed[ARR_FIXED_COUNT], attrib[ARR_ATTRIBUTES];
    gl_buffer_t *element;
    bool bound;
} gl_vao_t;

/* A single interleaved layout for the current VAO. Never retain a
 * mapped address: glBufferData can replace storage under the binding. */
typedef struct {
    gl_buffer_t *buffer;
    uintptr_t start;
    unsigned program, stride, bytes;
} gl_stream_layout_t;

enum { TF_OUTPUTS = 8 };
typedef struct {
    gl_buffer_t *buffer;
    size_t offset, size;
} gl_range_t;
typedef struct {
    bool live, bound, active, paused;
    unsigned program;
    int mode;
    size_t written[TF_OUTPUTS];
    gl_range_t dest[TF_OUTPUTS];
} gl_feedback_t;
typedef struct {
    char name[TF_OUTPUTS][64];
    int count, mode;
} gl_tf_request_t;
typedef struct {
    int count, mode;
    int offset[TF_OUTPUTS], width[TF_OUTPUTS], elements[TF_OUTPUTS];
    char name[TF_OUTPUTS][64];
} gl_tf_layout_t;

typedef struct {
    gl_buffer_t *uniform, *tf_buffer;
    gl_range_t ubo[ARR_SSBO];
    gl_feedback_t feedback[ARR_VAOS+1];
    unsigned tf_name;
    bool discard;
    gl_stream_layout_t stream;
    float current[ARR_ATTRIBUTES][4];
    gl_buffer_t pool[ARR_BUFFERS];
    gl_buffer_t *vertex, *storage, *base[ARR_SSBO];
    gl_vao_t default_vao, *vaos[ARR_VAOS+1], *vao;
    gl_array_source_t *fixed, *attrib;
    u32 vao_name, instance;
} gl_arrays_t;

#ifdef CZ_GL_EXTENDED_IMPL
static void arrays_init(cz_gl_ctx_t *c);
static void arrays_destroy(cz_gl_ctx_t *c);
static gl_array_source_t *arrays_fixed(int cap);
static bool arrays_get(int pname, int *out);
static bool arrays_ssbo(unsigned index, void **data, size_t *size);
static bool arrays_attrib(unsigned index, unsigned element, float out[4]);
#endif
