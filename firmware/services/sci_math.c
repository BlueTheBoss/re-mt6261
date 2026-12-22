/* Freestanding IEEE-754 scientific math & expression evaluator.
 * Zero libc/libm dependencies; stack-bounded recursive descent parser. */
#include <stddef.h>
#include "services/sci_math.h"

#define SCI_LN2_HI 0.693147180369123816490
#define SCI_LN2_LO 1.90821492927058770002e-10
#define SCI_LN2    0.693147180559945309417
#define SCI_LN10   2.30258509299404568402
#define SCI_SQRT2  1.41421356237309504880
#define SCI_SQRT3  1.73205080756887729353
#define SCI_PI_2   1.57079632679489661923
#define SCI_PI_4   0.78539816339744830962
#define SCI_PI_6   0.52359877559829887308

static double sci_nan(void)
{
    volatile double z = 0.0;
    return z / z;
}

static double sci_inf(int neg)
{
    volatile double z = 0.0;
    return neg ? (-1.0 / z) : (1.0 / z);
}

int sci_isnan(double x) { return x != x; }

int sci_isinf(double x) { return (x == x) && ((x - x) != 0.0); }

int sci_isfinite(double x) { return (x == x) && ((x - x) == 0.0); }

double sci_fabs(double x) { return (x < 0.0) ? -x : x; }

double sci_floor(double x)
{
    int64_t i;
    double d;
    if (!sci_isfinite(x) || sci_fabs(x) >= 4503599627370496.0) return x;
    i = (int64_t)x;
    d = (double)i;
    return (x < d) ? (d - 1.0) : d;
}

double sci_ceil(double x)
{
    int64_t i;
    double d;
    if (!sci_isfinite(x) || sci_fabs(x) >= 4503599627370496.0) return x;
    i = (int64_t)x;
    d = (double)i;
    return (x > d) ? (d + 1.0) : d;
}

double sci_fmod(double x, double y)
{
    double q;
    if (!sci_isfinite(x) || sci_isnan(y) || y == 0.0) return sci_nan();
    if (sci_isinf(y)) return x;
    q = x / y;
    q = (q < 0.0) ? sci_ceil(q) : sci_floor(q);
    return x - q * y;
}

static double sci_ldexp2(double m, int32_t k)
{
    while (k >= 1023) { m *= 8.9884656743115795e307; k -= 1023; }
    while (k <= -1022) { m *= 2.2250738585072014e-308; k += 1022; }
    if (k > 0) {
        double p = 1.0, b = 2.0;
        uint32_t uk = (uint32_t)k;
        while (uk > 0u) {
            if (uk & 1u) p *= b;
            uk >>= 1u;
            if (uk > 0u) b *= b;
        }
        m *= p;
    } else if (k < 0) {
        double p = 1.0, b = 0.5;
        uint32_t uk = (uint32_t)(-k);
        while (uk > 0u) {
            if (uk & 1u) p *= b;
            uk >>= 1u;
            if (uk > 0u) b *= b;
        }
        m *= p;
    }
    return m;
}

double sci_sqrt(double x)
{
    int32_t k = 0;
    double m, g;
    uint8_t i;
    if (x < 0.0 || sci_isnan(x)) return sci_nan();
    if (x == 0.0 || sci_isinf(x)) return x;
    m = x;
    while (m >= 2.0) { m *= 0.25; k++; }
    while (m < 0.5)  { m *= 4.0;  k--; }
    g = 0.5 * (m + 1.0);
    for (i = 0u; i < 6u; i++) g = 0.5 * (g + m / g);
    return sci_ldexp2(g, k);
}

double sci_cbrt(double x)
{
    int neg = 0;
    int32_t k = 0;
    double m, g;
    uint8_t i;
    if (sci_isnan(x) || sci_isinf(x) || x == 0.0) return x;
    if (x < 0.0) { neg = 1; x = -x; }
    m = x;
    while (m >= 8.0) { m *= 0.125; k++; }
    while (m < 1.0)  { m *= 8.0;   k--; }
    g = 0.35 * m + 0.65;
    for (i = 0u; i < 7u; i++) g = (2.0 * g + m / (g * g)) / 3.0;
    g = sci_ldexp2(g, k);
    return neg ? -g : g;
}

double sci_exp(double x)
{
    int32_t k;
    double r, term, sum;
    uint8_t i;
    if (sci_isnan(x)) return x;
    if (x > 709.782712893384) return sci_inf(0);
    if (x < -745.1332191019412) return 0.0;
    k = (int32_t)sci_floor(x / SCI_LN2 + 0.5);
    r = (x - (double)k * SCI_LN2_HI) - (double)k * SCI_LN2_LO;
    term = 1.0;
    sum = 1.0;
    for (i = 1u; i <= 18u; i++) {
        term *= r / (double)i;
        sum += term;
        if (sci_fabs(term) < 1e-17 * sci_fabs(sum)) break;
    }
    return sci_ldexp2(sum, k);
}

double sci_ln(double x)
{
    int32_t k = 0;
    double m, y, y2, term, sum;
    uint8_t i;
    if (sci_isnan(x) || x <= 0.0) return sci_nan();
    if (sci_isinf(x)) return x;
    m = x;
    while (m >= SCI_SQRT2)       { m *= 0.5; k++; }
    while (m < SCI_SQRT2 * 0.5)  { m *= 2.0; k--; }
    y = (m - 1.0) / (m + 1.0);
    y2 = y * y;
    term = y;
    sum = y;
    for (i = 3u; i <= 25u; i = (uint8_t)(i + 2u)) {
        term *= y2;
        sum += term / (double)i;
    }
    return 2.0 * sum + (double)k * SCI_LN2;
}

double sci_log10(double x) { return sci_ln(x) / SCI_LN10; }
double sci_log2(double x)  { return sci_ln(x) / SCI_LN2; }

double sci_pow(double x, double y)
{
    double iy;
    if (sci_isnan(x) || sci_isnan(y)) return sci_nan();
    if (y == 0.0) return 1.0;
    if (x == 1.0) return 1.0;
    iy = sci_floor(y);
    if (y == iy && sci_fabs(y) <= 1048576.0) {
        int neg_exp = (y < 0.0);
        uint32_t e = (uint32_t)(neg_exp ? -y : y);
        double res = 1.0, base = x;
        while (e > 0u) {
            if (e & 1u) res *= base;
            e >>= 1u;
            if (e > 0u) base *= base;
        }
        return neg_exp ? (1.0 / res) : res;
    }
    if (x == 0.0) return (y > 0.0) ? 0.0 : sci_inf(0);
    if (x < 0.0) return sci_nan();
    return sci_exp(y * sci_ln(x));
}

static double sci_sin_red(double r)
{
    double r2 = r * r, term = r, sum = r;
    uint8_t i;
    for (i = 3u; i <= 21u; i = (uint8_t)(i + 2u)) {
        term *= -r2 / ((double)(i - 1u) * (double)i);
        sum += term;
    }
    return sum;
}

static double sci_cos_red(double r)
{
    double r2 = r * r, term = 1.0, sum = 1.0;
    uint8_t i;
    for (i = 2u; i <= 20u; i = (uint8_t)(i + 2u)) {
        term *= -r2 / ((double)(i - 1u) * (double)i);
        sum += term;
    }
    return sum;
}

static void sci_sincos_rad(double x, double *s_out, double *c_out)
{
    int64_t q = (int64_t)sci_floor(x / SCI_PI_2 + 0.5);
    double r = x - (double)q * SCI_PI_2;
    double sr = sci_sin_red(r), cr = sci_cos_red(r);
    switch ((uint8_t)(q & 3)) {
    case 0: *s_out =  sr; *c_out =  cr; break;
    case 1: *s_out =  cr; *c_out = -sr; break;
    case 2: *s_out = -sr; *c_out = -cr; break;
    default:*s_out = -cr; *c_out =  sr; break;
    }
}

static void sci_sincos_ang(double x, sci_angle_t ang, double *s_out, double *c_out)
{
    if (!sci_isfinite(x)) { *s_out = sci_nan(); *c_out = sci_nan(); return; }
    if (ang == SCI_ANG_DEG || ang == SCI_ANG_GRAD) {
        double period = (ang == SCI_ANG_DEG) ? 360.0 : 400.0;
        double q90 = (ang == SCI_ANG_DEG) ? 90.0 : 100.0;
        double d = sci_fmod(x, period);
        int64_t q;
        double rem, rad, sr, cr;
        if (d < 0.0) d += period;
        q = (int64_t)sci_floor(d / q90 + 0.5);
        rem = d - (double)q * q90;
        if (sci_fabs(rem) < 1e-13) rem = 0.0;
        rad = rem * (SCI_PI_2 / q90);
        sr = (rem == 0.0) ? 0.0 : sci_sin_red(rad);
        cr = (rem == 0.0) ? 1.0 : sci_cos_red(rad);
        switch ((uint8_t)(q & 3)) {
        case 0: *s_out =  sr; *c_out =  cr; break;
        case 1: *s_out =  cr; *c_out = -sr; break;
        case 2: *s_out = -sr; *c_out = -cr; break;
        default:*s_out = -cr; *c_out =  sr; break;
        }
        return;
    }
    sci_sincos_rad(x, s_out, c_out);
}

static double sci_from_rad(double r, sci_angle_t ang)
{
    if (ang == SCI_ANG_DEG)  return r * (180.0 / SCI_PI);
    if (ang == SCI_ANG_GRAD) return r * (200.0 / SCI_PI);
    return r;
}

double sci_sin(double x, sci_angle_t ang)
{
    double s, c;
    sci_sincos_ang(x, ang, &s, &c);
    return s;
}

double sci_cos(double x, sci_angle_t ang)
{
    double s, c;
    sci_sincos_ang(x, ang, &s, &c);
    return c;
}

double sci_tan(double x, sci_angle_t ang)
{
    double s, c;
    sci_sincos_ang(x, ang, &s, &c);
    if (sci_fabs(c) < 1e-15) return sci_nan();
    return s / c;
}

static double sci_atan_rad(double x)
{
    int neg = 0, recip = 0, hi = 0;
    double a, u, u2, term, sum, res;
    uint8_t i;
    if (sci_isnan(x)) return x;
    if (sci_isinf(x)) return (x < 0.0) ? -SCI_PI_2 : SCI_PI_2;
    if (x < 0.0) { neg = 1; x = -x; }
    if (x > 1.0) { recip = 1; x = 1.0 / x; }
    if (x > 0.2679491924311227) {
        hi = 1;
        a = (SCI_SQRT3 * x - 1.0) / (SCI_SQRT3 + x);
    } else {
        a = x;
    }
    u = a;
    u2 = u * u;
    term = u;
    sum = u;
    for (i = 3u; i <= 23u; i = (uint8_t)(i + 2u)) {
        term *= -u2;
        sum += term / (double)i;
    }
    res = hi ? (SCI_PI_6 + sum) : sum;
    if (recip) res = SCI_PI_2 - res;
    return neg ? -res : res;
}

double sci_atan(double x, sci_angle_t ang)
{
    return sci_from_rad(sci_atan_rad(x), ang);
}

double sci_atan2(double y, double x, sci_angle_t ang)
{
    double r;
    if (sci_isnan(x) || sci_isnan(y)) return sci_nan();
    if (x > 0.0) r = sci_atan_rad(y / x);
    else if (x < 0.0) r = (y >= 0.0) ? (sci_atan_rad(y / x) + SCI_PI)
                                     : (sci_atan_rad(y / x) - SCI_PI);
    else if (y > 0.0) r = SCI_PI_2;
    else if (y < 0.0) r = -SCI_PI_2;
    else r = 0.0;
    return sci_from_rad(r, ang);
}

double sci_asin(double x, sci_angle_t ang)
{
    if (sci_isnan(x) || x < -1.0 || x > 1.0) return sci_nan();
    if (x == 1.0)  return sci_from_rad(SCI_PI_2, ang);
    if (x == -1.0) return sci_from_rad(-SCI_PI_2, ang);
    return sci_from_rad(sci_atan_rad(x / sci_sqrt(1.0 - x * x)), ang);
}

double sci_acos(double x, sci_angle_t ang)
{
    if (sci_isnan(x) || x < -1.0 || x > 1.0) return sci_nan();
    return sci_from_rad(SCI_PI_2 - sci_asin(x, SCI_ANG_RAD), ang);
}

double sci_sinh(double x) { return 0.5 * (sci_exp(x) - sci_exp(-x)); }
double sci_cosh(double x) { return 0.5 * (sci_exp(x) + sci_exp(-x)); }
double sci_tanh(double x)
{
    double e2;
    if (x > 20.0) return 1.0;
    if (x < -20.0) return -1.0;
    e2 = sci_exp(2.0 * x);
    return (e2 - 1.0) / (e2 + 1.0);
}

sci_err_t sci_fact(double x, double *out)
{
    double ix, r = 1.0;
    uint32_t n, i;
    if (out == NULL) return SCI_ERR_SYNTAX;
    if (!sci_isfinite(x) || x < 0.0) return SCI_ERR_DOMAIN;
    ix = sci_floor(x);
    if (sci_fabs(x - ix) > 1e-9) return SCI_ERR_DOMAIN;
    if (ix > 170.0) return SCI_ERR_OVERFLOW;
    n = (uint32_t)ix;
    for (i = 2u; i <= n; i++) r *= (double)i;
    *out = r;
    return SCI_OK;
}

/* ---- Recursive-descent expression evaluator ---- */

typedef struct {
    const char *p;
    sci_angle_t ang;
    double      ans;
    sci_err_t   err;
    uint8_t     depth;
} sci_parser_t;

static void skip_ws(sci_parser_t *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t') ps->p++;
}

static int is_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }

static int str_eq_ci(const char *a, uint8_t len, const char *b)
{
    uint8_t i;
    for (i = 0u; i < len; i++) {
        char ca = a[i], cb = b[i];
        if (cb == '\0') return 0;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return b[len] == '\0';
}

static double parse_expr(sci_parser_t *ps);

static int can_implicit_mul(sci_parser_t *ps)
{
    char c;
    skip_ws(ps);
    c = *ps->p;
    return (c == '(' || is_alpha(c) || is_digit(c) || c == '.');
}

static double apply_func(sci_parser_t *ps, const char *name, uint8_t len, double v)
{
    if (str_eq_ci(name, len, "sin"))   return sci_sin(v, ps->ang);
    if (str_eq_ci(name, len, "cos"))   return sci_cos(v, ps->ang);
    if (str_eq_ci(name, len, "tan"))   return sci_tan(v, ps->ang);
    if (str_eq_ci(name, len, "asin"))  return sci_asin(v, ps->ang);
    if (str_eq_ci(name, len, "acos"))  return sci_acos(v, ps->ang);
    if (str_eq_ci(name, len, "atan"))  return sci_atan(v, ps->ang);
    if (str_eq_ci(name, len, "sinh"))  return sci_sinh(v);
    if (str_eq_ci(name, len, "cosh"))  return sci_cosh(v);
    if (str_eq_ci(name, len, "tanh"))  return sci_tanh(v);
    if (str_eq_ci(name, len, "ln"))    return sci_ln(v);
    if (str_eq_ci(name, len, "log"))   return sci_log10(v);
    if (str_eq_ci(name, len, "log2"))  return sci_log2(v);
    if (str_eq_ci(name, len, "sqrt"))  return sci_sqrt(v);
    if (str_eq_ci(name, len, "cbrt"))  return sci_cbrt(v);
    if (str_eq_ci(name, len, "exp"))   return sci_exp(v);
    if (str_eq_ci(name, len, "abs"))   return sci_fabs(v);
    if (str_eq_ci(name, len, "floor")) return sci_floor(v);
    if (str_eq_ci(name, len, "ceil"))  return sci_ceil(v);
    if (str_eq_ci(name, len, "inv")) {
        if (v == 0.0) { ps->err = SCI_ERR_DIV0; return 0.0; }
        return 1.0 / v;
    }
    if (str_eq_ci(name, len, "fact")) {
        double out = 0.0;
        sci_err_t e = sci_fact(v, &out);
        if (e != SCI_OK) ps->err = e;
        return out;
    }
    ps->err = SCI_ERR_SYNTAX;
    return 0.0;
}

static double parse_number(sci_parser_t *ps)
{
    double val = 0.0, frac = 0.0, scale = 1.0;
    int has_digits = 0;
    while (is_digit(*ps->p)) {
        has_digits = 1;
        val = val * 10.0 + (double)(*ps->p - '0');
        ps->p++;
    }
    if (*ps->p == '.') {
        ps->p++;
        while (is_digit(*ps->p)) {
            has_digits = 1;
            scale *= 0.1;
            frac += (double)(*ps->p - '0') * scale;
            ps->p++;
        }
    }
    if (!has_digits) {
        ps->err = SCI_ERR_SYNTAX;
        return 0.0;
    }
    val += frac;
    /* scientific notation e.g. 1.5e-3 (only if 'e'/'E' followed by +/- or digit) */
    if ((*ps->p == 'e' || *ps->p == 'E') &&
        (is_digit(ps->p[1]) ||
         ((ps->p[1] == '+' || ps->p[1] == '-') && is_digit(ps->p[2])))) {
        int exp_neg = 0;
        int32_t ev = 0;
        ps->p++;
        if (*ps->p == '-') { exp_neg = 1; ps->p++; }
        else if (*ps->p == '+') { ps->p++; }
        while (is_digit(*ps->p)) {
            if (ev < 1000) ev = ev * 10 + (*ps->p - '0');
            ps->p++;
        }
        val *= sci_pow(10.0, exp_neg ? (double)(-ev) : (double)ev);
    }
    return val;
}

static double parse_primary(sci_parser_t *ps)
{
    double v = 0.0;
    skip_ws(ps);
    if (ps->err != SCI_OK) return 0.0;

    if (*ps->p == '(') {
        if (ps->depth >= 24u) { ps->err = SCI_ERR_SYNTAX; return 0.0; }
        ps->p++;
        ps->depth++;
        v = parse_expr(ps);
        ps->depth--;
        if (ps->err != SCI_OK) return 0.0;
        skip_ws(ps);
        if (*ps->p != ')') { ps->err = SCI_ERR_PAREN; return 0.0; }
        ps->p++;
        return v;
    }

    if (is_digit(*ps->p) || *ps->p == '.') {
        return parse_number(ps);
    }

    if (is_alpha(*ps->p)) {
        const char *start = ps->p;
        uint8_t len = 0u;
        while (is_alpha(*ps->p) || is_digit(*ps->p)) {
            if (len < 16u) len++;
            ps->p++;
        }
        skip_ws(ps);
        if (*ps->p == '(') {
            double arg;
            if (ps->depth >= 24u) { ps->err = SCI_ERR_SYNTAX; return 0.0; }
            ps->p++;
            ps->depth++;
            arg = parse_expr(ps);
            ps->depth--;
            if (ps->err != SCI_OK) return 0.0;
            skip_ws(ps);
            if (*ps->p != ')') { ps->err = SCI_ERR_PAREN; return 0.0; }
            ps->p++;
            v = apply_func(ps, start, len, arg);
            if (ps->err == SCI_OK && !sci_isfinite(v)) {
                ps->err = sci_isnan(v) ? SCI_ERR_DOMAIN : SCI_ERR_OVERFLOW;
            }
            return v;
        }
        if (str_eq_ci(start, len, "pi"))  return SCI_PI;
        if (str_eq_ci(start, len, "e"))   return SCI_E;
        if (str_eq_ci(start, len, "phi")) return SCI_PHI;
        if (str_eq_ci(start, len, "ans")) return ps->ans;
        if (str_eq_ci(start, len, "c"))   return 299792458.0;
        if (str_eq_ci(start, len, "g"))   return 9.80665;
        if (str_eq_ci(start, len, "Na"))  return 6.02214076e23;
        if (str_eq_ci(start, len, "h"))   return 6.62607015e-34;
        if (str_eq_ci(start, len, "kB"))  return 1.380649e-23;
        if (str_eq_ci(start, len, "R"))   return 8.314462618;
        ps->err = SCI_ERR_SYNTAX;
        return 0.0;
    }

    ps->err = SCI_ERR_SYNTAX;
    return 0.0;
}

static double parse_postfix(sci_parser_t *ps)
{
    double v = parse_primary(ps);
    for (;;) {
        if (ps->err != SCI_OK) return 0.0;
        skip_ws(ps);
        if (*ps->p == '!') {
            double out = 0.0;
            ps->p++;
            ps->err = sci_fact(v, &out);
            if (ps->err != SCI_OK) return 0.0;
            v = out;
        } else if (*ps->p == '%') {
            ps->p++;
            v *= 0.01;
        } else {
            break;
        }
    }
    return v;
}

static double parse_unary(sci_parser_t *ps);

static double parse_power(sci_parser_t *ps)
{
    double base = parse_postfix(ps);
    if (ps->err != SCI_OK) return 0.0;
    skip_ws(ps);
    if (*ps->p == '^') {
        double expv;
        ps->p++;
        expv = parse_unary(ps);
        if (ps->err != SCI_OK) return 0.0;
        base = sci_pow(base, expv);
        if (!sci_isfinite(base)) {
            ps->err = sci_isnan(base) ? SCI_ERR_DOMAIN : SCI_ERR_OVERFLOW;
            return 0.0;
        }
    }
    return base;
}

static double parse_unary(sci_parser_t *ps)
{
    skip_ws(ps);
    if (*ps->p == '+') { ps->p++; return parse_unary(ps); }
    if (*ps->p == '-') { ps->p++; return -parse_unary(ps); }
    return parse_power(ps);
}

static double parse_term(sci_parser_t *ps)
{
    double v = parse_unary(ps);
    for (;;) {
        if (ps->err != SCI_OK) return 0.0;
        skip_ws(ps);
        if (*ps->p == '*' || *ps->p == 'X') {
            ps->p++;
            v *= parse_unary(ps);
        } else if (*ps->p == '/') {
            double d;
            ps->p++;
            d = parse_unary(ps);
            if (ps->err != SCI_OK) return 0.0;
            if (d == 0.0) { ps->err = SCI_ERR_DIV0; return 0.0; }
            v /= d;
        } else if (can_implicit_mul(ps)) {
            v *= parse_power(ps);
        } else {
            break;
        }
        if (!sci_isfinite(v)) {
            ps->err = sci_isnan(v) ? SCI_ERR_DOMAIN : SCI_ERR_OVERFLOW;
            return 0.0;
        }
    }
    return v;
}

static double parse_expr(sci_parser_t *ps)
{
    double v = parse_term(ps);
    for (;;) {
        if (ps->err != SCI_OK) return 0.0;
        skip_ws(ps);
        if (*ps->p == '+') {
            ps->p++;
            v += parse_term(ps);
        } else if (*ps->p == '-') {
            ps->p++;
            v -= parse_term(ps);
        } else {
            break;
        }
        if (!sci_isfinite(v)) {
            ps->err = sci_isnan(v) ? SCI_ERR_DOMAIN : SCI_ERR_OVERFLOW;
            return 0.0;
        }
    }
    return v;
}

sci_err_t sci_eval(const char *expr, sci_angle_t ang, double ans, double *out)
{
    sci_parser_t ps;
    double res;
    if (expr == NULL || out == NULL || expr[0] == '\0') return SCI_ERR_SYNTAX;
    ps.p = expr;
    ps.ang = ang;
    ps.ans = ans;
    ps.err = SCI_OK;
    ps.depth = 0u;
    res = parse_expr(&ps);
    if (ps.err != SCI_OK) return ps.err;
    skip_ws(&ps);
    if (*ps.p != '\0') return (*ps.p == ')') ? SCI_ERR_PAREN : SCI_ERR_SYNTAX;
    if (!sci_isfinite(res)) return sci_isnan(res) ? SCI_ERR_DOMAIN : SCI_ERR_OVERFLOW;
    if (sci_fabs(res) < 1e-13) res = 0.0;
    *out = res;
    return SCI_OK;
}

uint8_t sci_fmt(double val, sci_fmt_t mode, char *dst, uint8_t cap)
{
    uint8_t pos = 0u;
    double a;
    int use_sci = 0;
    if (dst == NULL || cap < 2u) return 0u;
    if (!sci_isfinite(val)) {
        const char *s = sci_isnan(val) ? "ERR" : "INF";
        while (*s && pos + 1u < cap) dst[pos++] = *s++;
        dst[pos] = '\0';
        return pos;
    }
    if (sci_fabs(val) < 1e-13) val = 0.0;
    if (val < 0.0) {
        dst[pos++] = '-';
        val = -val;
    }
    a = val;
    if (a == 0.0) {
        dst[pos++] = '0';
        dst[pos] = '\0';
        return pos;
    }
    if (mode == SCI_FMT_SCI || a >= 1e9 || a < 1e-4) use_sci = 1;

    if (use_sci) {
        int32_t exp10 = 0;
        double m = a;
        uint64_t scaled;
        uint8_t i;
        char digs[7];
        uint8_t dlen = 6u;
        while (m >= 10.0) { m *= 0.1; exp10++; }
        while (m < 1.0)   { m *= 10.0; exp10--; }
        scaled = (uint64_t)(m * 100000.0 + 0.5);
        if (scaled >= 1000000ULL) { scaled /= 10ULL; exp10++; }
        for (i = 0u; i < 6u; i++) {
            digs[5u - i] = (char)('0' + (scaled % 10ULL));
            scaled /= 10ULL;
        }
        while (dlen > 1u && digs[dlen - 1u] == '0') dlen--;
        if (pos + 1u < cap) dst[pos++] = digs[0];
        if (dlen > 1u && pos + 1u < cap) {
            dst[pos++] = '.';
            for (i = 1u; i < dlen && pos + 1u < cap; i++) dst[pos++] = digs[i];
        }
        if (pos + 1u < cap) dst[pos++] = 'e';
        if (exp10 < 0) {
            if (pos + 1u < cap) dst[pos++] = '-';
            exp10 = -exp10;
        }
        if (exp10 == 0) {
            if (pos + 1u < cap) dst[pos++] = '0';
        } else {
            char eb[6];
            uint8_t el = 0u;
            while (exp10 > 0 && el < 6u) {
                eb[el++] = (char)('0' + (exp10 % 10));
                exp10 /= 10;
            }
            while (el > 0u && pos + 1u < cap) dst[pos++] = eb[--el];
        }
        dst[pos] = '\0';
        return pos;
    }

    /* Standard fixed/trimmed decimal: up to 9 significant digits */
    {
        uint64_t ip = (uint64_t)a;
        double frac = a - (double)ip;
        char ibuf[12];
        uint8_t il = 0u, dec_places = 0u, i;
        uint64_t fscale = 1ULL, fval;
        char fbuf[9];

        if (ip == 0ULL) {
            ibuf[il++] = '0';
        } else {
            uint64_t t = ip;
            while (t > 0ULL && il < 12u) {
                ibuf[il++] = (char)('0' + (t % 10ULL));
                t /= 10ULL;
            }
        }
        if (il < 9u) dec_places = (uint8_t)(9u - il);
        if (dec_places > 6u) dec_places = 6u;
        for (i = 0u; i < dec_places; i++) fscale *= 10ULL;
        fval = (uint64_t)(frac * (double)fscale + 0.5);
        if (fval >= fscale) {
            fval -= fscale;
            ip++;
            il = 0u;
            {
                uint64_t t = ip;
                while (t > 0ULL && il < 12u) {
                    ibuf[il++] = (char)('0' + (t % 10ULL));
                    t /= 10ULL;
                }
            }
        }
        while (il > 0u && pos + 1u < cap) dst[pos++] = ibuf[--il];
        if (dec_places > 0u && fval > 0ULL) {
            uint8_t fl = dec_places;
            for (i = 0u; i < dec_places; i++) {
                fbuf[dec_places - 1u - i] = (char)('0' + (fval % 10ULL));
                fval /= 10ULL;
            }
            while (fl > 0u && fbuf[fl - 1u] == '0') fl--;
            if (fl > 0u && pos + 1u < cap) {
                dst[pos++] = '.';
                for (i = 0u; i < fl && pos + 1u < cap; i++) dst[pos++] = fbuf[i];
            }
        }
        dst[pos] = '\0';
        return pos;
    }
}
