#include "lab.h"

static void screen(cz_lab_scene_t *s, unsigned frame)
{
    (void)frame;
    static const unsigned corners[] = {0, 1, 3, 0, 3, 2};
    s->depth = false;
    for (unsigned i = 0; i < 6; i++) {
        int x = corners[i] & 1, y = corners[i] >> 1;
        s->verts[s->count++] = (cz_v3d_nv_vertex_t){
            x * 320 * 16, y * 170 * 16, .5f, 1, 2*x-1, 2*y-1, 0
        };
    }
}

const cz_lab_experiment_t cz_lab_experiments[] = {
    {"tiles", cz_lab_tiles, CZ_V3D_FS_GOURAUD},
    {"depth", cz_lab_depth, CZ_V3D_FS_GOURAUD},
    {"overdraw", cz_lab_overdraw, CZ_V3D_FS_GOURAUD},
    {"terrain", cz_lab_terrain, CZ_V3D_FS_GOURAUD},
    {"tunnel", cz_lab_tunnel, CZ_V3D_FS_GOURAUD},
    {"ribbon", cz_lab_ribbon, CZ_V3D_FS_GOURAUD},
    {"particles", cz_lab_particles, CZ_V3D_FS_GOURAUD},
    {"cloth", cz_lab_cloth, CZ_V3D_FS_GOURAUD},
    {"city", cz_lab_city, CZ_V3D_FS_GOURAUD},
    {"torus", cz_lab_torus, CZ_V3D_FS_GOURAUD},
    {"eclipse", cz_lab_eclipse, CZ_V3D_FS_GOURAUD},
    {"subpixel", cz_lab_subpixel, CZ_V3D_FS_GOURAUD},
    {"zfight", cz_lab_zfight, CZ_V3D_FS_GOURAUD},
    {"seams", cz_lab_seams, CZ_V3D_FS_GOURAUD},
    {"perspective", cz_lab_perspective, CZ_V3D_FS_GOURAUD},
    {"clip", cz_lab_clip, CZ_V3D_FS_GOURAUD},
    {"listquad", cz_lab_listquad, CZ_V3D_FS_GOURAUD},
    {"strip", cz_lab_strip, CZ_V3D_FS_GOURAUD},
    {"fan", cz_lab_fan, CZ_V3D_FS_GOURAUD},
    {"winding", cz_lab_winding, CZ_V3D_FS_GOURAUD},
    {"reject", cz_lab_reject, CZ_V3D_FS_GOURAUD},
    {"rings", screen, CZ_V3D_FS_RINGS},
    {"plasma", screen, CZ_V3D_FS_PLASMA},
    {"checker", screen, CZ_V3D_FS_CHECKER},
    {"julia", screen, CZ_V3D_FS_JULIA},
    {"lens", screen, CZ_V3D_FS_LENS},
};

const unsigned cz_lab_count = sizeof(cz_lab_experiments)/sizeof(cz_lab_experiments[0]);
