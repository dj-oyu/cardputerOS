/* ES reflection reports byte offsets in the std140 source, independently
 * of the packed locations used to feed each executable stage. */
static sg_binary *block_program(unsigned id)
{
    sg_program *p = sg_prog(id);
    if (!p) return NULL;
    if (!p->linked) {
        gl_error(GL_INVALID_OPERATION);
        return NULL;
    }
    return p->exe;
}

void glGetUniformIndices(unsigned id, int count, const char *const *names, unsigned *indices)
{
    sg_binary *b = block_program(id);
    if (!b) return;
    if (count < 0 || (count && (!names || !indices))) return gl_error(GL_INVALID_VALUE);
    for (int i = 0; i < count; ++i) {
        if (!names[i]) return gl_error(GL_INVALID_VALUE);
        indices[i] = GL_INVALID_INDEX;
        for (int j = 0; j < b->count; ++j) {
            const sg_uniform *u = b->uniforms+j;
            if (!strcmp(names[i], u->active) || !strcmp(names[i], u->decl->name)) {
                indices[i] = j;
                break;
            }
        }
    }
}

static int uniform_block(const sg_binary *b, const sg_uniform *u)
{
    if (!u->decl->block) return -1;
    int k = u->offset[0] < 0;
    return b->block_map[k][u->decl->block-1];
}

void glGetActiveUniformsiv(unsigned id, int count, const unsigned *indices, int pname, int *params)
{
    sg_binary *b = block_program(id);
    if (!b) return;
    if (count < 0 || (count && (!indices || !params))) return gl_error(GL_INVALID_VALUE);
    if (pname < GL_UNIFORM_TYPE || pname > GL_UNIFORM_IS_ROW_MAJOR) return gl_error(GL_INVALID_ENUM);
    for (int i = 0; i < count; ++i)
        if (indices[i] >= (unsigned)b->count) return gl_error(GL_INVALID_VALUE);
    for (int i = 0; i < count; ++i) {
        const sg_uniform *u = b->uniforms+indices[i];
        const sg_symbol *s = u->decl;
        int block = uniform_block(b,u), cols = sg_columns(s->type);
        int v = -1;
        switch (pname) {
        case GL_UNIFORM_TYPE: {
            int n;
            unsigned type = 0;
            glGetActiveUniform(id,indices[i],0,NULL,&n,&type,NULL);
            v = type;
            break;
        }
        case GL_UNIFORM_SIZE: v = s->count; break;
        case GL_UNIFORM_NAME_LENGTH: v = (int)strlen(u->active)+1; break;
        case GL_UNIFORM_BLOCK_INDEX: v = block; break;
        case GL_UNIFORM_IS_ROW_MAJOR: v = 0; break;
        case GL_UNIFORM_ARRAY_STRIDE: if (block >= 0) v = s->is_array ? 16*cols : 0; break;
        case GL_UNIFORM_MATRIX_STRIDE: if (block >= 0) v = cols > 1 ? 16 : 0; break;
        case GL_UNIFORM_OFFSET:
            if (block >= 0) {
                int k = u->offset[0] < 0;
                const sl_stage_t *stage = k ? &b->fs.stage->layout : &b->vs.stage->layout;
                const sl_block_t *decl = stage->block+s->block-1;
                for (unsigned j = decl->first; j < decl->first+decl->count; ++j)
                    if (stage->uniform[j].offset == (unsigned)u->offset[k])
                        v = 4*stage->uniform[j].block_word;
            }
            break;
        }
        params[i] = v;
    }
}

void glGetActiveUniformBlockiv(unsigned id, unsigned index, int pname, int *params)
{
    sg_binary *b = block_program(id);
    if (!b) return;
    if (!params || index >= b->nblock) return gl_error(GL_INVALID_VALUE);
    const sl_block_t *d = b->block[index].decl;
    switch (pname) {
    case GL_UNIFORM_BLOCK_BINDING: *params = b->block[index].binding; break;
    case GL_UNIFORM_BLOCK_DATA_SIZE: *params = d->words*4; break;
    case GL_UNIFORM_BLOCK_NAME_LENGTH: *params = (int)strlen(d->name)+1; break;
    case GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS: *params = d->count; break;
    case GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES:
        for (int i = 0; i < b->count; ++i)
            if (uniform_block(b, b->uniforms+i) == (int)index) *params++ = i;
        break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER:
    case GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER: {
        int k = pname == GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER;
        const sl_stage_t *s = k ? &b->fs.stage->layout : &b->vs.stage->layout;
        *params = 0;
        for (unsigned i = 0; i < s->nblock; ++i)
            if (b->block_map[k][i] == index) *params = 1;
        break;
    }
    default: gl_error(GL_INVALID_ENUM); break;
    }
}

void glGetActiveUniformBlockName(unsigned id, unsigned index, int size, int *length, char *name)
{
    sg_binary *b = block_program(id);
    if (!b) return;
    if (size < 0 || (size && !name) || index >= b->nblock) return gl_error(GL_INVALID_VALUE);
    sg_log(b->block[index].decl->name, size, length, name);
}
