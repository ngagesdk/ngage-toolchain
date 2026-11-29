/* host-side accuracy test for libngage_fixmath (build with any C compiler) */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ngage/fixed.h"
static double fx2d(ngage_fixed a) { return a / 65536.0; }
static int fails = 0;
static void check(const char *n, double got, double want, double tol) {
    double err = fabs(got - want);
    if (err > tol) { printf("FAIL %s: got %f want %f\n", n, got, want); fails++; }
}
int main(void) {
    double x, maxe[8] = {0};
    char buf[32];
    for (x = -20; x <= 20; x += 0.01) {
        ngage_fixed f = (ngage_fixed)lround(x * 65536);
        double e;
        e = fabs(fx2d(ngage_fx_sin(f)) - sin(x)); if (e > maxe[0]) maxe[0] = e;
        e = fabs(fx2d(ngage_fx_cos(f)) - cos(x)); if (e > maxe[1]) maxe[1] = e;
        if (x > 0) { e = fabs(fx2d(ngage_fx_sqrt(f)) - sqrt(x)); if (e > maxe[2]) maxe[2] = e; }
        if (x > 0.05) { e = fabs(fx2d(ngage_fx_log(f)) - log(x)); if (e > maxe[3]) maxe[3] = e; }
        if (x < 9 && x > -8) { e = fabs(fx2d(ngage_fx_exp(f)) - exp(x)) - 2.0/65536; e = e > 0 ? e / exp(x) : 0; if (e > maxe[4]) maxe[4] = e; }
        e = fabs(fx2d(ngage_fx_atan2(f, 65536 * 3)) - atan2(x, 3)); if (e > maxe[5]) maxe[5] = e;
        e = fabs(fx2d(ngage_fx_from_float((float)x)) - x); if (e > maxe[6]) maxe[6] = e;
        e = fabs(ngage_fx_to_float(f) - x); if (e > maxe[7]) maxe[7] = e;
        check("div", fx2d(ngage_fx_div(f, 3 * 65536)), x / 3, 2.0 / 65536);
        check("from_double", fx2d(ngage_fx_from_double(x)), x, 1.0 / 65536);
        check("to_double", ngage_fx_to_double(f), f / 65536.0, 1e-9);
    }
    printf("max err sin %.6f cos %.6f sqrt %.6f log %.6f exp(rel) %.6f atan2 %.6f f2fx %.6f fx2f %.6f\n",
           maxe[0], maxe[1], maxe[2], maxe[3], maxe[4], maxe[5], maxe[6], maxe[7]);
    check("sin", maxe[0], 0, 0.0005); check("cos", maxe[1], 0, 0.0005); check("sqrt", maxe[2], 0, 0.0001);
    check("log", maxe[3], 0, 0.002); check("exp", maxe[4], 0, 0.002); check("atan2", maxe[5], 0, 0.0005);
    check("f2fx", maxe[6], 0, 1.0 / 65536); check("fx2f", maxe[7], 0, 0.0001);
    check("NGAGE_FX", NGAGE_FX(1.5), 98304, 0);
    check("mul", fx2d(ngage_fx_mul(NGAGE_FX(1.5), NGAGE_FX(-2.25))), -3.375, 1e-6);
    ngage_fx_format(buf, sizeof buf, NGAGE_FX(-12.3456), 3);
    if (strcmp(buf, "-12.346")) { printf("FAIL format: %s\n", buf); fails++; }
    check("hypot", fx2d(ngage_fx_hypot(NGAGE_FX(3), NGAGE_FX(4))), 5, 0.001);
    check("hypot big", fx2d(ngage_fx_hypot(NGAGE_FX(3000), NGAGE_FX(4000))), 5000, 0.5);
    check("pow", fx2d(ngage_fx_pow(NGAGE_FX(2), NGAGE_FX(3))), 8, 0.05);
    printf(fails ? "%d FAILURES\n" : "all fixmath tests passed\n", fails);
    return fails != 0;
}
