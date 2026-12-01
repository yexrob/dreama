// Writes every GLSL source in xr_shaders.c to its own file so glslangValidator
// can compile them on the build machine. A shader that the headset's driver
// refuses (a reserved word, a type error) otherwise only shows up as a dead
// feature on the device.
#include <stdio.h>
#include "xr_shaders.h"

static int dump(const char* dir, const char* name, const char* src) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE* f = fopen(path, "w");
    if (f == NULL) {
        perror(path);
        return 1;
    }
    fputs(src, f);
    fclose(f);
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <out-dir>\n", argv[0]);
        return 2;
    }
    int bad = 0;
#include "build/shader_list.inc"
    return bad;
}
