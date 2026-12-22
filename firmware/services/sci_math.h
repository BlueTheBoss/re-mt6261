#ifndef LAVA_SCI_MATH_H
#define LAVA_SCI_MATH_H

#include <stdint.h>

typedef enum {
    SCI_ANG_DEG = 0,
    SCI_ANG_RAD = 1,
    SCI_ANG_GRAD = 2
} sci_angle_t;

typedef enum {
    SCI_OK = 0,
    SCI_ERR_SYNTAX = 1,
    SCI_ERR_DIV0 = 2,
    SCI_ERR_DOMAIN = 3,
    SCI_ERR_OVERFLOW = 4,
    SCI_ERR_PAREN = 5
} sci_err_t;

typedef enum {
    SCI_FMT_AUTO = 0,
    SCI_FMT_SCI = 1
} sci_fmt_t;

#define SCI_PI  3.14159265358979323846
#define SCI_E   2.71828182845904523536
#define SCI_PHI 1.61803398874989484820

double sci_fabs(double x);
double sci_floor(double x);
double sci_ceil(double x);
double sci_fmod(double x, double y);
int    sci_isnan(double x);
int    sci_isinf(double x);
int    sci_isfinite(double x);

double sci_sqrt(double x);
double sci_cbrt(double x);
double sci_exp(double x);
double sci_ln(double x);
double sci_log10(double x);
double sci_log2(double x);
double sci_pow(double x, double y);

double sci_sin(double x, sci_angle_t ang);
double sci_cos(double x, sci_angle_t ang);
double sci_tan(double x, sci_angle_t ang);
double sci_asin(double x, sci_angle_t ang);
double sci_acos(double x, sci_angle_t ang);
double sci_atan(double x, sci_angle_t ang);
double sci_atan2(double y, double x, sci_angle_t ang);

double sci_sinh(double x);
double sci_cosh(double x);
double sci_tanh(double x);

sci_err_t sci_fact(double x, double *out);

sci_err_t sci_eval(const char *expr, sci_angle_t ang, double ans, double *out);
uint8_t   sci_fmt(double val, sci_fmt_t mode, char *dst, uint8_t cap);

#endif /* LAVA_SCI_MATH_H */
