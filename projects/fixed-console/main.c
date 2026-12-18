/* Fixed-point by default: build with -DNGAGE_FIXED_POINT=OFF to get IEEE floats
 * from the very same source. */
#include <ngage/real.h>

typedef struct { ngage_real x, y, vx, vy; } Particle;

static Particle p[64];

static void step(ngage_real dt)
{
    int i;
    for (i = 0; i < 64; ++i) {
        p[i].vy += ngage_real_mul(NGAGE_REAL(9.81), dt);
        p[i].x += ngage_real_mul(p[i].vx, dt);
        p[i].y += ngage_real_mul(p[i].vy, dt);
        if (p[i].y > NGAGE_REAL(200)) {
            p[i].y = NGAGE_REAL(200);
            p[i].vy = -ngage_real_mul(p[i].vy, NGAGE_REAL(0.8));
        }
    }
}

int main(int argc, char **argv)
{
    int i, frame;
    (void)argc; (void)argv;
    for (i = 0; i < 64; ++i) {
        p[i].x = ngage_real_from_int(i * 3);
        p[i].vx = ngage_real_mul(ngage_real_cos(ngage_real_from_int(i)), NGAGE_REAL(20));
    }
    for (frame = 0; frame < 600; ++frame)
        step(NGAGE_REAL(1.0 / 60.0));
    return ngage_real_to_int(p[10].y);
}
