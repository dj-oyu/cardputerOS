// The lit torus of the V3D benchmark (apps/v3dbench, scene 4) as a sketch:
// 672 triangles, every vertex computed in each frame.  F5 shows the cost.
#define PI 3.14159265f
#define SEG_U 24
#define SEG_V 14

const int order[6] = {0, 2, 1, 0, 3, 2};     // counter-clockwise from outside

void torus_pt(float u, float v, float R, float r, float *p, float *n, float *c)
{
    float cu = cosf(u), su = sinf(u);
    float cv = cosf(v), sv = sinf(v);
    n[0] = cv * cu;
    n[1] = sv;
    n[2] = cv * su;
    p[0] = (R + r * cv) * cu;
    p[1] = r * sv;
    p[2] = (R + r * cv) * su;
    c[0] = 0.55f + 0.45f * cu;
    c[1] = 0.55f + 0.45f * sv;
    c[2] = 0.55f + 0.45f * su;
}

void setup(void)
{
    float ambient[4] = {0.28f, 0.28f, 0.32f, 1}, diffuse[4] = {0.85f, 0.85f, 0.85f, 1};
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    const float none[4] = {0, 0, 0, 1};
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, none);   // only the ambient light of LIGHT0
    glLightfv(GL_LIGHT0, GL_AMBIENT, ambient);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, diffuse);
    glClearColor(0.04f, 0.06f, 0.11f, 1);
    glMatrixMode(GL_PROJECTION);
    float aspect = (float)tglHeight() / tglWidth();
    glFrustum(-0.55f, 0.55f, -0.55f * aspect, 0.55f * aspect, 0.5f, 24);
    glMatrixMode(GL_MODELVIEW);
}

void draw(float t)
{
    float light[4] = {0.4f, 0.7f, 0.6f, 0};
    float du = 2 * PI / SEG_U, dv = 2 * PI / SEG_V;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -3.9f);
    glLightfv(GL_LIGHT0, GL_POSITION, light);
    glRotatef(t * 60, 0.45f, 1, 0.3f);
    glBegin(GL_TRIANGLES);
    for (int iu = 0; iu < SEG_U; iu++) {
        float u0 = iu * du, u1 = (iu + 1) * du;
        for (int iv = 0; iv < SEG_V; iv++) {
            float v0 = iv * dv, v1 = (iv + 1) * dv;
            float p[4][3], n[4][3], c[4][3];
            torus_pt(u0, v0, 1.2f, 0.44f, p[0], n[0], c[0]);
            torus_pt(u1, v0, 1.2f, 0.44f, p[1], n[1], c[1]);
            torus_pt(u1, v1, 1.2f, 0.44f, p[2], n[2], c[2]);
            torus_pt(u0, v1, 1.2f, 0.44f, p[3], n[3], c[3]);
            for (int k = 0; k < 6; k++) {
                int j = order[k];
                glNormal3fv(n[j]);
                glColor3fv(c[j]);
                glVertex3fv(p[j]);
            }
        }
    }
    glEnd();
}
