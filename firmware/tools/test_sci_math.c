#include <stdio.h>
#include <string.h>
#include "services/sci_math.h"

static int g_fails = 0;

static void chk_near(const char *expr, sci_angle_t ang, double ans, double want, double tol)
{
    double got = 0.0;
    sci_err_t e = sci_eval(expr, ang, ans, &got);
    double diff = sci_fabs(got - want);
    if (e != SCI_OK || diff > tol) {
        printf("FAIL %s: err=%d got=%.10g want=%.10g\n", expr, (int)e, got, want);
        g_fails++;
    } else {
        printf("PASS %s -> %.10g\n", expr, got);
    }
}

static void chk_err(const char *expr, sci_err_t want)
{
    double got = 0.0;
    sci_err_t e = sci_eval(expr, SCI_ANG_DEG, 0.0, &got);
    if (e != want) {
        printf("FAIL %s: err=%d want=%d\n", expr, (int)e, (int)want);
        g_fails++;
    } else {
        printf("PASS %s -> err %d\n", expr, (int)e);
    }
}

static void chk_fmt(double v, sci_fmt_t m, const char *want)
{
    char buf[32];
    sci_fmt(v, m, buf, (uint8_t)sizeof(buf));
    if (strcmp(buf, want) != 0) {
        printf("FAIL fmt(%g): got '%s' want '%s'\n", v, buf, want);
        g_fails++;
    } else {
        printf("PASS fmt -> '%s'\n", buf);
    }
}

int main(void)
{
    chk_near("12+34", SCI_ANG_DEG, 0.0, 46.0, 1e-12);
    chk_near("2+3*4", SCI_ANG_DEG, 0.0, 14.0, 1e-12);
    chk_near("(2+3)*4", SCI_ANG_DEG, 0.0, 20.0, 1e-12);
    chk_near("2^3^2", SCI_ANG_DEG, 0.0, 512.0, 1e-12);
    chk_near("-2^2", SCI_ANG_DEG, 0.0, -4.0, 1e-12);
    chk_near("(-2)^2", SCI_ANG_DEG, 0.0, 4.0, 1e-12);
    chk_near("2sin(30)+cos(60)", SCI_ANG_DEG, 0.0, 1.5, 1e-11);
    chk_near("tan(45)", SCI_ANG_DEG, 0.0, 1.0, 1e-11);
    chk_near("sin(pi/6)", SCI_ANG_RAD, 0.0, 0.5, 1e-11);
    chk_near("sin(50)", SCI_ANG_GRAD, 0.0, sci_sqrt(2.0) * 0.5, 1e-11);
    chk_near("asin(0.5)", SCI_ANG_DEG, 0.0, 30.0, 1e-9);
    chk_near("acos(0.5)", SCI_ANG_DEG, 0.0, 60.0, 1e-9);
    chk_near("atan(1)", SCI_ANG_DEG, 0.0, 45.0, 1e-9);
    chk_near("sqrt(144)+cbrt(27)", SCI_ANG_DEG, 0.0, 15.0, 1e-11);
    chk_near("ln(e^3)", SCI_ANG_DEG, 0.0, 3.0, 1e-11);
    chk_near("log(1000)", SCI_ANG_DEG, 0.0, 3.0, 1e-11);
    chk_near("log2(256)", SCI_ANG_DEG, 0.0, 8.0, 1e-11);
    chk_near("5!", SCI_ANG_DEG, 0.0, 120.0, 1e-12);
    chk_near("2pi", SCI_ANG_DEG, 0.0, 2.0 * SCI_PI, 1e-12);
    chk_near("ans*2+1", SCI_ANG_DEG, 10.5, 22.0, 1e-12);
    chk_near("50%", SCI_ANG_DEG, 0.0, 0.5, 1e-12);
    chk_near("sinh(0)+cosh(0)", SCI_ANG_DEG, 0.0, 1.0, 1e-12);

    chk_err("1/0", SCI_ERR_DIV0);
    chk_err("sqrt(-1)", SCI_ERR_DOMAIN);
    chk_err("ln(0)", SCI_ERR_DOMAIN);
    chk_err("(1+2", SCI_ERR_PAREN);
    chk_err("1+2)", SCI_ERR_PAREN);
    chk_err("171!", SCI_ERR_OVERFLOW);

    chk_fmt(46.0, SCI_FMT_AUTO, "46");
    chk_fmt(3.1415926, SCI_FMT_AUTO, "3.141593");
    chk_fmt(-0.0, SCI_FMT_AUTO, "0");
    chk_fmt(1234567890.0, SCI_FMT_AUTO, "1.23457e9");
    chk_fmt(0.00001234, SCI_FMT_AUTO, "1.234e-5");
    chk_fmt(42.5, SCI_FMT_SCI, "4.25e1");

    printf("SCI MATH TEST %s (%d failures)\n", g_fails ? "FAIL" : "OK", g_fails);
    return g_fails ? 1 : 0;
}
