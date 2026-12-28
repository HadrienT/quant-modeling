// Port of Peter Jäckel's "Let's Be Rational" reference code; see
// include/quantModeling/engines/analytic/lets_be_rational.hpp for the sources and for
// Jäckel's notice, which this file is distributed under:
//
//   Copyright © 2013-2014 Peter Jäckel.
//   Permission to use, copy, modify, and distribute this software is freely
//   granted, provided that this notice is preserved.

#include "quantModeling/engines/analytic/lets_be_rational.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>

namespace quantModeling::lets_be_rational
{
    namespace
    {
        constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
        const double SQRT_DBL_EPSILON = std::sqrt(DBL_EPSILON);
        const double FOURTH_ROOT_DBL_EPSILON = std::sqrt(SQRT_DBL_EPSILON);
        const double EIGHTH_ROOT_DBL_EPSILON = std::sqrt(FOURTH_ROOT_DBL_EPSILON);
        const double SIXTEENTH_ROOT_DBL_EPSILON = std::sqrt(EIGHTH_ROOT_DBL_EPSILON);
        const double SQRT_DBL_MIN = std::sqrt(DBL_MIN);
        const double SQRT_DBL_MAX = std::sqrt(DBL_MAX);
        constexpr double DENORMALIZATION_CUTOFF = 0.0;

        constexpr double ONE_OVER_SQRT_TWO = 0.7071067811865475244008443621048490392848359376887;
        constexpr double ONE_OVER_SQRT_TWO_PI = 0.3989422804014326779399460599343818684758586311649;
        constexpr double SQRT_TWO_PI = 2.506628274631000502415765284811045253006986740610;
        constexpr double TWO_PI = 6.283185307179586476925286766559005768394338798750;
        constexpr double SQRT_PI_OVER_TWO = 1.253314137315500251207882642405522626503493370305;
        constexpr double SQRT_THREE = 1.732050807568877293527446341505872366942805253810;
        constexpr double SQRT_ONE_OVER_THREE = 0.577350269189625764509148780501957455647601751270;
        constexpr double TWO_PI_OVER_SQRT_TWENTY_SEVEN = 1.209199576156145233729385505094770488189377498728;
        constexpr double PI_OVER_SIX = 0.523598775598298873077107230546583814032861566563;

        constexpr int kMaximumIterations = 2;
        constexpr double kAsymptoticExpansionAccuracyThreshold = -10.0;
        const double kSmallTExpansionThreshold = 2.0 * SIXTEENTH_ROOT_DBL_EPSILON;

        /// ln(F / K). Near the money, log1p of the exact difference (Sterbenz)
        /// keeps x to relative precision; ln of the rounded ratio would carry
        /// an absolute error of one ulp of 1, which, for s small, is a relative
        /// error of 1e-11 on the price. Jäckel's reference code takes the ratio.
        double log_moneyness(double F, double K)
        {
            const double d = F - K;
            return std::fabs(d) < 0.5 * K ? std::log1p(d / K) : std::log(F / K);
        }

        double square(double x)
        {
            return x * x;
        }
        bool is_below_horizon(double x)
        {
            return std::fabs(x) < DENORMALIZATION_CUTOFF;
        }

        // ── Cody's erf family (Math. Comp. 1969), as in Jäckel's erf_cody.cpp ──

        double calerf(double x, int jint)
        {
            static constexpr double a[5] = {3.1611237438705656, 113.864154151050156, 377.485237685302021,
                                            3209.37758913846947, .185777706184603153};
            static constexpr double b[4] = {23.6012909523441209, 244.024637934444173, 1282.61652607737228,
                                            2844.23683343917062};
            static constexpr double c[9] = {.564188496988670089, 8.88314979438837594, 66.1191906371416295,
                                            298.635138197400131, 881.95222124176909, 1712.04761263407058,
                                            2051.07837782607147, 1230.33935479799725, 2.15311535474403846e-8};
            static constexpr double d[8] = {15.7449261107098347, 117.693950891312499, 537.181101862009858,
                                            1621.38957456669019, 3290.79923573345963, 4362.61909014324716,
                                            3439.36767414372164, 1230.33935480374942};
            static constexpr double p[6] = {.305326634961232344, .360344899949804439, .125781726111229246,
                                            .0160837851487422766, 6.58749161529837803e-4, .0163153871373020978};
            static constexpr double q[5] = {2.56852019228982242, 1.87295284992346725, .527905102951428412,
                                            .0605183413124413191, .00233520497626869185};
            constexpr double zero = 0.0, half = 0.5, one = 1.0, two = 2.0, four = 4.0;
            constexpr double sqrpi = 0.56418958354775628695, thresh = 0.46875, sixten = 16.0;
            constexpr double xinf = 1.79e308, xneg = -26.628, xsmall = 1.11e-16, xbig = 26.543, xhuge = 6.71e7,
                             xmax = 2.53e307;

            const double y = std::fabs(x);
            double result, ysq, xnum, xden, del;
            if (y <= thresh)
            {
                ysq = zero;
                if (y > xsmall)
                    ysq = y * y;
                xnum = a[4] * ysq;
                xden = ysq;
                for (int i = 0; i < 3; ++i)
                {
                    xnum = (xnum + a[i]) * ysq;
                    xden = (xden + b[i]) * ysq;
                }
                result = x * (xnum + a[3]) / (xden + b[3]);
                if (jint != 0)
                    result = one - result;
                if (jint == 2)
                    result *= std::exp(ysq);
                return result;
            }
            if (y <= four)
            {
                xnum = c[8] * y;
                xden = y;
                for (int i = 0; i < 7; ++i)
                {
                    xnum = (xnum + c[i]) * y;
                    xden = (xden + d[i]) * y;
                }
                result = (xnum + c[7]) / (xden + d[7]);
                if (jint != 2)
                {
                    ysq = std::trunc(y * sixten) / sixten;
                    del = (y - ysq) * (y + ysq);
                    result *= std::exp(-ysq * ysq) * std::exp(-del);
                }
            }
            else
            {
                result = zero;
                bool done = false;
                if (y >= xbig)
                {
                    if (jint != 2 || y >= xmax)
                        done = true;
                    else if (y >= xhuge)
                    {
                        result = sqrpi / y;
                        done = true;
                    }
                }
                if (!done)
                {
                    ysq = one / (y * y);
                    xnum = p[5] * ysq;
                    xden = ysq;
                    for (int i = 0; i < 4; ++i)
                    {
                        xnum = (xnum + p[i]) * ysq;
                        xden = (xden + q[i]) * ysq;
                    }
                    result = ysq * (xnum + p[4]) / (xden + q[4]);
                    result = (sqrpi - result) / y;
                    if (jint != 2)
                    {
                        ysq = std::trunc(y * sixten) / sixten;
                        del = (y - ysq) * (y + ysq);
                        result *= std::exp(-ysq * ysq) * std::exp(-del);
                    }
                }
            }
            // Fix up for a negative argument, erf, etc.
            if (jint == 0)
            {
                result = (half - result) + half;
                if (x < zero)
                    result = -result;
            }
            else if (jint == 1)
            {
                if (x < zero)
                    result = two - result;
            }
            else if (x < zero)
            {
                if (x < xneg)
                    result = xinf;
                else
                {
                    ysq = std::trunc(x * sixten) / sixten;
                    del = (x - ysq) * (x + ysq);
                    const double e = std::exp(ysq * ysq) * std::exp(del);
                    result = e + e - result;
                }
            }
            return result;
        }

        double erfc_cody(double x)
        {
            return calerf(x, 1);
        }

        double norm_pdf(double x)
        {
            return ONE_OVER_SQRT_TWO_PI * std::exp(-0.5 * x * x);
        }

        /// Phi, with an asymptotic expansion below -10 (Jäckel's normaldistribution.cpp).
        double norm_cdf(double z)
        {
            if (z <= -10.0)
            {
                double sum = 1.0;
                if (z >= -1.0 / SQRT_DBL_EPSILON)
                {
                    const double zsqr = z * z;
                    double i = 1.0, g = 1.0, a = DBL_MAX, lasta;
                    do
                    {
                        lasta = a;
                        const double x = (4.0 * i - 3.0) / zsqr;
                        const double y = x * ((4.0 * i - 1.0) / zsqr);
                        a = g * (x - y);
                        sum -= a;
                        g *= y;
                        ++i;
                        a = std::fabs(a);
                    } while (lasta > a && a >= std::fabs(sum * DBL_EPSILON));
                }
                return -norm_pdf(z) * sum / z;
            }
            return 0.5 * erfc_cody(-z * ONE_OVER_SQRT_TWO);
        }

        /// Wichura's AS241, PPND16.
        double inverse_norm_cdf(double u)
        {
            if (u <= 0.0)
                return std::log(u);
            if (u >= 1.0)
                return std::log(1.0 - u);
            const double q = u - 0.5;
            if (std::fabs(q) <= 0.425)
            {
                const double r = 0.180625 - q * q;
                return q *
                       (((((((2509.0809287301226727 * r + 33430.575583588128105) * r + 67265.770927008700853) * r +
                            45921.953931549871457) *
                               r +
                           13731.693765509461125) *
                              r +
                          1971.5909503065514427) *
                             r +
                         133.14166789178437745) *
                            r +
                        3.387132872796366608) /
                       (((((((5226.495278852545925 * r + 28729.085735721942674) * r + 39307.89580009271061) * r +
                            21213.794301586595867) *
                               r +
                           5394.1960214247511077) *
                              r +
                          687.1870074920579083) *
                             r +
                         42.313330701600911252) *
                            r +
                        1.0);
            }
            double r = q < 0.0 ? u : 1.0 - u;
            r = std::sqrt(-std::log(r));
            double ret;
            if (r < 5.0)
            {
                r -= 1.6;
                ret = (((((((7.7454501427834140764e-4 * r + 0.0227238449892691845833) * r + 0.24178072517745061177) *
                               r +
                           1.27045825245236838258) *
                              r +
                          3.64784832476320460504) *
                             r +
                         5.7694972214606914055) *
                            r +
                        4.6303378461565452959) *
                           r +
                       1.42343711074968357734) /
                      (((((((1.05075007164441684324e-9 * r + 5.475938084995344946e-4) * r + 0.0151986665636164571966) *
                               r +
                           0.14810397642748007459) *
                              r +
                          0.68976733498510000455) *
                             r +
                         1.6763848301838038494) *
                            r +
                        2.05319162663775882187) *
                           r +
                       1.0);
            }
            else
            {
                r -= 5.0;
                ret = (((((((2.01033439929228813265e-7 * r + 2.71155556874348757815e-5) * r +
                            0.0012426609473880784386) *
                               r +
                           0.026532189526576123093) *
                              r +
                          0.29656057182850489123) *
                             r +
                         1.7848265399172913358) *
                            r +
                        5.4637849111641143699) *
                           r +
                       6.6579046435011037772) /
                      (((((((2.04426310338993978564e-15 * r + 1.4215117583164458887e-7) * r +
                            1.8463183175100546818e-5) *
                               r +
                           7.868691311456132591e-4) *
                              r +
                          0.0148753612908506148525) *
                             r +
                         0.13692988092273580531) *
                            r +
                        0.59983220655588793769) *
                           r +
                       1.0);
            }
            return q < 0.0 ? -ret : ret;
        }

        // ── Delbourgo-Gregory rational cubic (Jäckel's rationalcubic.cpp) ──

        const double kMinimumRationalCubicControl = -(1.0 - SQRT_DBL_EPSILON);
        const double kMaximumRationalCubicControl = 2.0 / (DBL_EPSILON * DBL_EPSILON);

        bool is_zero(double x)
        {
            return std::fabs(x) < DBL_MIN;
        }

        double rational_cubic_interpolation(double x, double x_l, double x_r, double y_l, double y_r, double d_l,
                                            double d_r, double r)
        {
            const double h = x_r - x_l;
            if (std::fabs(h) <= 0.0)
                return 0.5 * (y_l + y_r);
            const double t = (x - x_l) / h;
            if (!(r >= kMaximumRationalCubicControl))
            {
                const double omt = 1.0 - t, t2 = t * t, omt2 = omt * omt;
                return (y_r * t2 * t + (r * y_r - h * d_r) * t2 * omt + (r * y_l + h * d_l) * t * omt2 +
                        y_l * omt2 * omt) /
                       (1.0 + (r - 3.0) * t * omt);
            }
            return y_r * t + y_l * (1.0 - t);
        }

        double control_to_fit_second_derivative_at_left(double x_l, double x_r, double y_l, double y_r, double d_l,
                                                        double d_r, double second_derivative_l)
        {
            const double h = x_r - x_l;
            const double numerator = 0.5 * h * second_derivative_l + (d_r - d_l);
            if (is_zero(numerator))
                return 0.0;
            const double denominator = (y_r - y_l) / h - d_l;
            if (is_zero(denominator))
                return numerator > 0.0 ? kMaximumRationalCubicControl : kMinimumRationalCubicControl;
            return numerator / denominator;
        }

        double control_to_fit_second_derivative_at_right(double x_l, double x_r, double y_l, double y_r, double d_l,
                                                         double d_r, double second_derivative_r)
        {
            const double h = x_r - x_l;
            const double numerator = 0.5 * h * second_derivative_r + (d_r - d_l);
            if (is_zero(numerator))
                return 0.0;
            const double denominator = d_r - (y_r - y_l) / h;
            if (is_zero(denominator))
                return numerator > 0.0 ? kMaximumRationalCubicControl : kMinimumRationalCubicControl;
            return numerator / denominator;
        }

        double minimum_rational_cubic_control(double d_l, double d_r, double s, bool prefer_shape_preservation)
        {
            const bool monotonic = d_l * s >= 0.0 && d_r * s >= 0.0;
            const bool convex = d_l <= s && s <= d_r;
            const bool concave = d_l >= s && s >= d_r;
            if (!monotonic && !convex && !concave)
                return kMinimumRationalCubicControl;
            const double d_r_m_d_l = d_r - d_l, d_r_m_s = d_r - s, s_m_d_l = s - d_l;
            double r1 = -DBL_MAX, r2 = r1;
            if (monotonic)
            {
                if (!is_zero(s))
                    r1 = (d_r + d_l) / s;
                else if (prefer_shape_preservation)
                    r1 = kMaximumRationalCubicControl;
            }
            if (convex || concave)
            {
                if (!(is_zero(s_m_d_l) || is_zero(d_r_m_s)))
                    r2 = std::max(std::fabs(d_r_m_d_l / d_r_m_s), std::fabs(d_r_m_d_l / s_m_d_l));
                else if (prefer_shape_preservation)
                    r2 = kMaximumRationalCubicControl;
            }
            else if (monotonic && prefer_shape_preservation)
                r2 = kMaximumRationalCubicControl;
            return std::max(kMinimumRationalCubicControl, std::max(r1, r2));
        }

        double convex_control_to_fit_second_derivative_at_left(double x_l, double x_r, double y_l, double y_r,
                                                               double d_l, double d_r, double second_derivative_l,
                                                               bool prefer_shape_preservation)
        {
            const double r =
                control_to_fit_second_derivative_at_left(x_l, x_r, y_l, y_r, d_l, d_r, second_derivative_l);
            const double r_min =
                minimum_rational_cubic_control(d_l, d_r, (y_r - y_l) / (x_r - x_l), prefer_shape_preservation);
            return std::max(r, r_min);
        }

        double convex_control_to_fit_second_derivative_at_right(double x_l, double x_r, double y_l, double y_r,
                                                                double d_l, double d_r, double second_derivative_r,
                                                                bool prefer_shape_preservation)
        {
            const double r =
                control_to_fit_second_derivative_at_right(x_l, x_r, y_l, y_r, d_l, d_r, second_derivative_r);
            const double r_min =
                minimum_rational_cubic_control(d_l, d_r, (y_r - y_l) / (x_r - x_l), prefer_shape_preservation);
            return std::max(r, r_min);
        }

        // ── The normalised Black function ──

        double householder_factor(double newton, double halley, double hh3)
        {
            return (1.0 + 0.5 * halley * newton) / (1.0 + newton * (halley + hh3 * newton / 6.0));
        }

        double normalised_intrinsic(double x, double q)
        {
            if (q * x <= 0.0)
                return 0.0;
            const double x2 = x * x;
            if (x2 < 98.0 * FOURTH_ROOT_DBL_EPSILON) // the series of 2 sinh(x / 2)
                return std::fabs(std::max(
                    (q < 0.0 ? -1.0 : 1.0) * x *
                        (1.0 + x2 * (1.0 / 24.0 + x2 * (1.0 / 1920.0 + x2 * (1.0 / 322560.0 + 1.0 / 92897280.0 * x2)))),
                    0.0));
            const double b_max = std::exp(0.5 * x);
            return std::fabs(std::max((q < 0.0 ? -1.0 : 1.0) * (b_max - 1.0 / b_max), 0.0));
        }

        double normalised_intrinsic_call(double x)
        {
            return normalised_intrinsic(x, 1.0);
        }

        double asymptotic_expansion_of_normalised_black_call(double h, double t)
        {
            const double e = (t / h) * (t / h);
            const double r = (h + t) * (h - t);
            const double q = (h / r) * (h / r);
            // Jäckel's eq. (2.9), up to order 17 in q.
            const double sum = (2.0 + q * (-6.0E0 - 2.0 * e + 3.0 * q * (1.0E1 + e * (2.0E1 + 2.0 * e) + 5.0 * q * (-1.4E1 + e * (-7.0E1 + e * (-4.2E1 - 2.0 * e)) + 7.0 * q * (1.8E1 + e * (1.68E2 + e * (2.52E2 + e * (7.2E1 + 2.0 * e))) + 9.0 * q * (-2.2E1 + e * (-3.3E2 + e * (-9.24E2 + e * (-6.6E2 + e * (-1.1E2 - 2.0 * e)))) + 1.1E1 * q * (2.6E1 + e * (5.72E2 + e * (2.574E3 + e * (3.432E3 + e * (1.43E3 + e * (1.56E2 + 2.0 * e))))) + 1.3E1 * q * (-3.0E1 + e * (-9.1E2 + e * (-6.006E3 + e * (-1.287E4 + e * (-1.001E4 + e * (-2.73E3 + e * (-2.1E2 - 2.0 * e)))))) + 1.5E1 * q * (3.4E1 + e * (1.36E3 + e * (1.2376E4 + e * (3.8896E4 + e * (4.862E4 + e * (2.4752E4 + e * (4.76E3 + e * (2.72E2 + 2.0 * e))))))) + 1.7E1 * q * (-3.8E1 + e * (-1.938E3 + e * (-2.3256E4 + e * (-1.00776E5 + e * (-1.84756E5 + e * (-1.51164E5 + e * (-5.4264E4 + e * (-7.752E3 + e * (-3.42E2 - 2.0 * e)))))))) + 1.9E1 * q * (4.2E1 + e * (2.66E3 + e * (4.0698E4 + e * (2.3256E5 + e * (5.8786E5 + e * (7.05432E5 + e * (4.0698E5 + e * (1.08528E5 + e * (1.197E4 + e * (4.2E2 + 2.0 * e))))))))) + 2.1E1 * q * (-4.6E1 + e * (-3.542E3 + e * (-6.7298E4 + e * (-4.90314E5 + e * (-1.63438E6 + e * (-2.704156E6 + e * (-2.288132E6 + e * (-9.80628E5 + e * (-2.01894E5 + e * (-1.771E4 + e * (-5.06E2 - 2.0 * e)))))))))) + 2.3E1 * q * (5.0E1 + e * (4.6E3 + e * (1.0626E5 + e * (9.614E5 + e * (4.08595E6 + e * (8.9148E6 + e * (1.04006E7 + e * (6.53752E6 + e * (2.16315E6 + e * (3.542E5 + e * (2.53E4 + e * (6.0E2 + 2.0 * e))))))))))) + 2.5E1 * q * (-5.4E1 + e * (-5.85E3 + e * (-1.6146E5 + e * (-1.77606E6 + e * (-9.37365E6 + e * (-2.607579E7 + e * (-4.01166E7 + e * (-3.476772E7 + e * (-1.687257E7 + e * (-4.44015E6 + e * (-5.9202E5 + e * (-3.51E4 + e * (-7.02E2 - 2.0 * e)))))))))))) + 2.7E1 * q * (5.8E1 + e * (7.308E3 + e * (2.3751E5 + e * (3.12156E6 + e * (2.003001E7 + e * (6.919458E7 + e * (1.3572783E8 + e * (1.5511752E8 + e * (1.0379187E8 + e * (4.006002E7 + e * (8.58429E6 + e * (9.5004E5 + e * (4.7502E4 + e * (8.12E2 + 2.0 * e))))))))))))) + 2.9E1 * q * (-6.2E1 + e * (-8.99E3 + e * (-3.39822E5 + e * (-5.25915E6 + e * (-4.032015E7 + e * (-1.6934463E8 + e * (-4.1250615E8 + e * (-6.0108039E8 + e * (-5.3036505E8 + e * (-2.8224105E8 + e * (-8.870433E7 + e * (-1.577745E7 + e * (-1.472562E6 + e * (-6.293E4 + e * (-9.3E2 - 2.0 * e)))))))))))))) + 3.1E1 * q * (6.6E1 + e * (1.0912E4 + e * (4.74672E5 + e * (8.544096E6 + e * (7.71342E7 + e * (3.8707344E8 + e * (1.14633288E9 + e * (2.07431664E9 + e * (2.33360622E9 + e * (1.6376184E9 + e * (7.0963464E8 + e * (1.8512208E8 + e * (2.7768312E7 + e * (2.215136E6 + e * (8.184E4 + e * (1.056E3 + 2.0 * e))))))))))))))) + 3.3E1 * (-7.0E1 + e * (-1.309E4 + e * (-6.49264E5 + e * (-1.344904E7 + e * (-1.4121492E8 + e * (-8.344518E8 + e * (-2.9526756E9 + e * (-6.49588632E9 + e * (-9.0751353E9 + e * (-8.1198579E9 + e * (-4.6399188E9 + e * (-1.6689036E9 + e * (-3.67158792E8 + e * (-4.707164E7 + e * (-3.24632E6 + e * (-1.0472E5 + e * (-1.19E3 - 2.0 * e))))))))))))))))) * q)))))))))))))))));
            const double b = ONE_OVER_SQRT_TWO_PI * std::exp(-0.5 * (h * h + t * t)) * (t / r) * sum;
            return std::fabs(std::max(b, 0.0));
        }

        double small_t_expansion_of_normalised_black_call(double h, double t)
        {
            const double a = 1.0 + h * (0.5 * SQRT_TWO_PI) * erfcx(-ONE_OVER_SQRT_TWO * h);
            const double w = t * t, h2 = h * h;
            const double expansion = 2 * t * (a + w * ((-1 + 3 * a + a * h2) / 6 + w * ((-7 + 15 * a + h2 * (-1 + 10 * a + a * h2)) / 120 + w * ((-57 + 105 * a + h2 * (-18 + 105 * a + h2 * (-1 + 21 * a + a * h2))) / 5040 + w * ((-561 + 945 * a + h2 * (-285 + 1260 * a + h2 * (-33 + 378 * a + h2 * (-1 + 36 * a + a * h2)))) / 362880 + w * ((-6555 + 10395 * a + h2 * (-4680 + 17325 * a + h2 * (-840 + 6930 * a + h2 * (-52 + 990 * a + h2 * (-1 + 55 * a + a * h2))))) / 39916800 + ((-89055 + 135135 * a + h2 * (-82845 + 270270 * a + h2 * (-20370 + 135135 * a + h2 * (-1926 + 25740 * a + h2 * (-75 + 2145 * a + h2 * (-1 + 78 * a + a * h2)))))) * w) / 6227020800.0))))));
            const double b = ONE_OVER_SQRT_TWO_PI * std::exp(-0.5 * (h * h + t * t)) * expansion;
            return std::fabs(std::max(b, 0.0));
        }

        double normalised_black_call_using_erfcx(double h, double t)
        {
            const double b = 0.5 * std::exp(-0.5 * (h * h + t * t)) *
                             (erfcx(-ONE_OVER_SQRT_TWO * (h + t)) - erfcx(-ONE_OVER_SQRT_TWO * (h - t)));
            return std::fabs(std::max(b, 0.0));
        }

        double normalised_black_call_using_norm_cdf(double x, double s)
        {
            const double h = x / s, t = 0.5 * s;
            const double b_max = std::exp(0.5 * x);
            const double b = norm_cdf(h + t) * b_max - norm_cdf(h - t) / b_max;
            return std::fabs(std::max(b, 0.0));
        }

        // ── The maps of the initial guess (Jäckel §4) ──

        void f_lower_map_and_derivatives(double x, double s, double &f, double &fp, double &fpp)
        {
            const double ax = std::fabs(x);
            const double z = SQRT_ONE_OVER_THREE * ax / s;
            const double y = z * z, s2 = s * s;
            const double Phi = norm_cdf(-z), phi = norm_pdf(z);
            fpp = PI_OVER_SIX * y / (s2 * s) * Phi *
                  (8.0 * SQRT_THREE * s * ax + (3.0 * s2 * (s2 - 8.0) - 8.0 * x * x) * Phi / phi) *
                  std::exp(2.0 * y + 0.25 * s2);
            if (is_below_horizon(s))
            {
                fp = 1.0;
                f = 0.0;
            }
            else
            {
                const double Phi2 = Phi * Phi;
                fp = TWO_PI * y * Phi2 * std::exp(y + 0.125 * s * s);
                f = is_below_horizon(x) ? 0.0 : TWO_PI_OVER_SQRT_TWENTY_SEVEN * ax * (Phi2 * Phi);
            }
        }

        void f_upper_map_and_derivatives(double x, double s, double &f, double &fp, double &fpp)
        {
            f = norm_cdf(-0.5 * s);
            if (is_below_horizon(x))
            {
                fp = -0.5;
                fpp = 0.0;
            }
            else
            {
                const double w = square(x / s);
                fp = -0.5 * std::exp(0.5 * w);
                fpp = SQRT_PI_OVER_TWO * std::exp(w + 0.125 * s * s) * w / s;
            }
        }

        double inverse_f_lower_map(double x, double f)
        {
            return is_below_horizon(f)
                       ? 0.0
                       : std::fabs(x / (SQRT_THREE *
                                        inverse_norm_cdf(std::pow(f / (TWO_PI_OVER_SQRT_TWENTY_SEVEN * std::fabs(x)),
                                                                  1.0 / 3.0))));
        }

        double inverse_f_upper_map(double f)
        {
            return -2.0 * inverse_norm_cdf(f);
        }

        /// One step of the bracketing safeguard shared by the three loops:
        /// after three reversals or a step out of the bracket, bisect.
        /// Returns false when the bracket has closed.
        bool safeguard(int iterations, int &reversals, double &s, double &ds, double s_left, double s_right)
        {
            if (iterations > 0 && (reversals == 3 || !(s > s_left && s < s_right)))
            {
                s = 0.5 * (s_left + s_right);
                if (s_right - s_left <= DBL_EPSILON * s)
                    return false;
                reversals = 0;
                ds = 0.0;
            }
            return true;
        }

        /// Jäckel's unchecked_normalised_implied_volatility_from_a_transformed_rational_guess_with_limited_iterations.
        double unchecked_normalised_implied_volatility(double beta, double x, double q, int N)
        {
            // Subtract the intrinsic value: price an out-of-the-money option.
            if (q * x > 0.0)
            {
                beta = std::fabs(std::max(beta - normalised_intrinsic(x, q), 0.0));
                q = -q;
            }
            // A put becomes a call by x -> -x.
            if (q < 0.0)
            {
                x = -x;
                q = -q;
            }
            if (beta <= 0.0 || beta < DENORMALIZATION_CUTOFF)
                return 0.0;
            const double b_max = std::exp(0.5 * x);
            if (beta >= b_max)
                return kNaN;

            int iterations = 0, reversals = 0;
            double f = -DBL_MAX, s = -DBL_MAX, ds = s, ds_previous = 0.0;
            double s_left = DBL_MIN, s_right = DBL_MAX;
            // The central point, where the normalised call is the most convex
            // in s, and its tangent's intercepts.
            const double s_c = std::sqrt(std::fabs(2.0 * x));
            const double b_c = normalised_black_call(x, s_c);
            const double v_c = normalised_vega(x, s_c);

            if (beta < b_c)
            {
                const double s_l = s_c - b_c / v_c;
                const double b_l = normalised_black_call(x, s_l);
                if (beta < b_l)
                {
                    // Lowest branch: the lower map, then Householder on ln b.
                    double f_l, fp_l, fpp_l;
                    f_lower_map_and_derivatives(x, s_l, f_l, fp_l, fpp_l);
                    const double r_ll =
                        convex_control_to_fit_second_derivative_at_right(0.0, b_l, 0.0, f_l, 1.0, fp_l, fpp_l, true);
                    f = rational_cubic_interpolation(beta, 0.0, b_l, 0.0, f_l, 1.0, fp_l, r_ll);
                    if (!(f > 0.0))
                    {
                        // The rational cubic failed: quadratic interpolation.
                        const double t = beta / b_l;
                        f = (f_l * t + b_l * (1.0 - t)) * t;
                    }
                    s = inverse_f_lower_map(x, f);
                    s_right = s_l;
                    // The objective ln(b) - ln(beta), which stays well
                    // conditioned when b is tiny.
                    for (; iterations < N && std::fabs(ds) > DBL_EPSILON * s; ++iterations)
                    {
                        if (ds * ds_previous < 0.0)
                            ++reversals;
                        if (!safeguard(iterations, reversals, s, ds, s_left, s_right))
                            break;
                        ds_previous = ds;
                        const double b = normalised_black_call(x, s);
                        const double bp = normalised_vega(x, s);
                        if (b > beta && s < s_right)
                            s_right = s;
                        else if (b < beta && s > s_left)
                            s_left = s;
                        if (b <= 0.0 || bp <= 0.0)
                            ds = 0.5 * (s_left + s_right) - s; // a denormal b: bisect
                        else
                        {
                            const double ln_b = std::log(b), ln_beta = std::log(beta);
                            const double bpob = bp / b;
                            const double h = x / s;
                            const double b_halley = h * h / s - s / 4.0;
                            const double newton = (ln_beta - ln_b) * ln_b / ln_beta / bpob;
                            const double halley = b_halley - bpob * (1.0 + 2.0 / ln_b);
                            const double b_hh3 = b_halley * b_halley - 3.0 * square(h / s) - 0.25;
                            const double hh3 = b_hh3 + 2.0 * square(bpob) * (1.0 + 3.0 / ln_b * (1.0 + 1.0 / ln_b)) -
                                               3.0 * b_halley * bpob * (1.0 + 2.0 / ln_b);
                            ds = newton * householder_factor(newton, halley, hh3);
                        }
                        ds = std::max(-0.5 * s, ds);
                        s += ds;
                    }
                    return s;
                }
                const double v_l = normalised_vega(x, s_l);
                const double r_lm = convex_control_to_fit_second_derivative_at_right(b_l, b_c, s_l, s_c, 1.0 / v_l,
                                                                                     1.0 / v_c, 0.0, false);
                s = rational_cubic_interpolation(beta, b_l, b_c, s_l, s_c, 1.0 / v_l, 1.0 / v_c, r_lm);
                s_left = s_l;
                s_right = s_c;
            }
            else
            {
                const double s_h = v_c > DBL_MIN ? s_c + (b_max - b_c) / v_c : s_c;
                const double b_h = normalised_black_call(x, s_h);
                if (beta <= b_h)
                {
                    const double v_h = normalised_vega(x, s_h);
                    const double r_hm = convex_control_to_fit_second_derivative_at_left(b_c, b_h, s_c, s_h, 1.0 / v_c,
                                                                                        1.0 / v_h, 0.0, false);
                    s = rational_cubic_interpolation(beta, b_c, b_h, s_c, s_h, 1.0 / v_c, 1.0 / v_h, r_hm);
                    s_left = s_c;
                    s_right = s_h;
                }
                else
                {
                    // Highest branch: the upper map, then Householder on
                    // ln((b_max - beta) / (b_max - b)).
                    double f_h, fp_h, fpp_h;
                    f_upper_map_and_derivatives(x, s_h, f_h, fp_h, fpp_h);
                    if (fpp_h > -SQRT_DBL_MAX && fpp_h < SQRT_DBL_MAX)
                    {
                        const double r_hh = convex_control_to_fit_second_derivative_at_left(b_h, b_max, f_h, 0.0, fp_h,
                                                                                            -0.5, fpp_h, true);
                        f = rational_cubic_interpolation(beta, b_h, b_max, f_h, 0.0, fp_h, -0.5, r_hh);
                    }
                    if (f <= 0.0)
                    {
                        const double h = b_max - b_h;
                        const double t = (beta - b_h) / h;
                        f = (f_h * (1.0 - t) + 0.5 * h * t) * (1.0 - t);
                    }
                    s = inverse_f_upper_map(f);
                    s_left = s_h;
                    if (beta > 0.5 * b_max)
                    {
                        for (; iterations < N && std::fabs(ds) > DBL_EPSILON * s; ++iterations)
                        {
                            if (ds * ds_previous < 0.0)
                                ++reversals;
                            if (!safeguard(iterations, reversals, s, ds, s_left, s_right))
                                break;
                            ds_previous = ds;
                            const double b = normalised_black_call(x, s);
                            const double bp = normalised_vega(x, s);
                            if (b > beta && s < s_right)
                                s_right = s;
                            else if (b < beta && s > s_left)
                                s_left = s;
                            if (b >= b_max || bp <= DBL_MIN)
                                ds = 0.5 * (s_left + s_right) - s;
                            else
                            {
                                const double b_max_minus_b = b_max - b;
                                const double g = std::log((b_max - beta) / b_max_minus_b);
                                const double gp = bp / b_max_minus_b;
                                const double b_halley = square(x / s) / s - s / 4.0;
                                const double b_hh3 = b_halley * b_halley - 3.0 * square(x / (s * s)) - 0.25;
                                const double newton = -g / gp;
                                const double halley = b_halley + gp;
                                const double hh3 = b_hh3 + gp * (2.0 * gp + 3.0 * b_halley);
                                ds = newton * householder_factor(newton, halley, hh3);
                            }
                            ds = std::max(-0.5 * s, ds);
                            s += ds;
                        }
                        return s;
                    }
                }
            }
            // The two central branches: Householder on b itself.
            for (; iterations < N && std::fabs(ds) > DBL_EPSILON * s; ++iterations)
            {
                if (ds * ds_previous < 0.0)
                    ++reversals;
                if (!safeguard(iterations, reversals, s, ds, s_left, s_right))
                    break;
                ds_previous = ds;
                const double b = normalised_black_call(x, s);
                const double bp = normalised_vega(x, s);
                if (b > beta && s < s_right)
                    s_right = s;
                else if (b < beta && s > s_left)
                    s_left = s;
                const double newton = (beta - b) / bp;
                const double halley = square(x / s) / s - s / 4.0;
                const double hh3 = halley * halley - 3.0 * square(x / (s * s)) - 0.25;
                ds = std::max(-0.5 * s, newton * householder_factor(newton, halley, hh3));
                s += ds;
            }
            return s;
        }
    } // namespace

    double erfcx(double x) noexcept
    {
        return calerf(x, 2);
    }

    double normalised_vega(double x, double s) noexcept
    {
        const double ax = std::fabs(x);
        if (ax <= 0.0)
            return ONE_OVER_SQRT_TWO_PI * std::exp(-0.125 * s * s);
        return s <= 0.0 || s <= ax * SQRT_DBL_MIN
                   ? 0.0
                   : ONE_OVER_SQRT_TWO_PI * std::exp(-0.5 * (square(x / s) + square(0.5 * s)));
    }

    double normalised_black_call(double x, double s) noexcept
    {
        if (x > 0.0)
            return normalised_intrinsic_call(x) + normalised_black_call(-x, s); // in-out duality
        const double ax = std::fabs(x);
        if (s <= ax * DENORMALIZATION_CUTOFF)
            return normalised_intrinsic_call(x);
        // Far out of the money and with little total variance.
        if (x < s * kAsymptoticExpansionAccuracyThreshold &&
            0.5 * s * s + x < s * (kSmallTExpansionThreshold + kAsymptoticExpansionAccuracyThreshold))
            return asymptotic_expansion_of_normalised_black_call(x / s, 0.5 * s);
        if (0.5 * s < kSmallTExpansionThreshold)
            return small_t_expansion_of_normalised_black_call(x / s, 0.5 * s);
        // Phi(h + t) dominates: no cancellation in the difference.
        if (x + 0.5 * s * s > s * 0.85)
            return normalised_black_call_using_norm_cdf(x, s);
        return normalised_black_call_using_erfcx(x / s, 0.5 * s);
    }

    double black(double F, double K, double sigma, double T, double q) noexcept
    {
        const double intrinsic = std::fabs(std::max(q < 0.0 ? K - F : F - K, 0.0));
        if (q * (F - K) > 0.0)
            q = -q; // price the out-of-the-money side, add the intrinsic value
        const double x = log_moneyness(F, K);
        const double time_value =
            std::sqrt(F) * std::sqrt(K) * normalised_black_call(q < 0.0 ? -x : x, sigma * std::sqrt(T));
        return intrinsic + std::max(0.0, time_value);
    }

    double implied_volatility(double price, double F, double K, double T, double q) noexcept
    {
        if (!(F > 0.0 && K > 0.0 && T > 0.0) || std::isnan(price))
            return kNaN;
        const double intrinsic = std::fabs(std::max(q < 0.0 ? K - F : F - K, 0.0));
        if (!(price > intrinsic))
            return kNaN; // no time value to invert
        const double max_price = q < 0.0 ? K : F;
        if (price >= max_price)
            return kNaN;
        const double x = log_moneyness(F, K);
        if (q * x > 0.0)
        {
            price = std::fabs(std::max(price - intrinsic, 0.0));
            q = -q;
        }
        const double s =
            unchecked_normalised_implied_volatility(price / (std::sqrt(F) * std::sqrt(K)), x, q, kMaximumIterations);
        if (!(s > 0.0) || !std::isfinite(s))
            return kNaN;
        return s / std::sqrt(T);
    }

} // namespace quantModeling::lets_be_rational
