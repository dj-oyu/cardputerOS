// A surface of triangle strips, computed every frame.
// Up and Down change the number of cells: watch script and V3D time.
#define MAX 40

static int cells = 20;
static float height[MAX + 1][MAX + 1];

float wave(float x, float z, float t)
{
    float r = sqrtf(x * x + z * z);
    return 0.35f * sinf(r * 4 - t * 3) / (1 + r);
}

void setup(void)
{
    tglFps(60);
    glEnable(GL_DEPTH_TEST);
    glClearColor(0.02, 0.03, 0.07, 1);
    glMatrixMode(GL_PROJECTION);
    gluPerspective(50, (float)tglWidth() / tglHeight(), 0.3, 30);
    glMatrixMode(GL_MODELVIEW);
}

void point(int i, int k)
{
    float s = 4.0f / cells, h = height[i][k];
    glColor3f(0.2f + h, 0.5f + h * 1.4f, 0.9f - h * 0.4f);
    glVertex3f(i * s - 2, h, k * s - 2);
}

void draw(float t)
{
    if (tglKey(KEY_UP) && cells < MAX) printf("%d cells\n", ++cells);
    if (tglKey(KEY_DOWN) && cells > 4) printf("%d cells\n", --cells);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    gluLookAt(3 * sinf(t * 0.3f), 2, 3 * cosf(t * 0.3f), 0, 0, 0, 0, 1, 0);
    for (int i = 0; i <= cells; i++)
        for (int k = 0; k <= cells; k++)
            height[i][k] = wave(i * 4.0f / cells - 2, k * 4.0f / cells - 2, t);
    for (int i = 0; i < cells; i++) {
        glBegin(GL_TRIANGLE_STRIP);
        for (int k = 0; k <= cells; k++) {
            point(i, k);
            point(i + 1, k);
        }
        glEnd();
    }
}
