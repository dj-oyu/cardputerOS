/* tgl_shots DIR FRAMES FILE.c...: the pictures of the programs, drawn by softgpu.c */
#include <cz/tgl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int n, char **v)
{
    static char src[TGL_SOURCE_MAX], out[16384], png[512];
    int bad = 0;
    for (int i = 3; i < n; i++) {
        FILE *f = fopen(v[i], "rb");
        if (!f) { perror(v[i]); return 1; }
        const size_t len = fread(src, 1, sizeof(src), f);
        fclose(f);
        const char *name = strrchr(v[i], '/') + 1;
        snprintf(png, sizeof(png), "%s/%.*s.png", v[1], (int)strlen(name) - 2, name);
        remove(png);
        if (tgl_report(src, len, atoi(v[2]), png, NULL, NULL, out, sizeof(out)) || !strstr(out, "\"dropped\":0,")) {
            printf("FAIL %s: %.300s\n", v[i], out);
            bad = 1;
        }
    }
    return bad;
}
