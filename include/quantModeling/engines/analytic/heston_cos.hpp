#ifndef ENGINE_ANALYTIC_HESTON_COS_HPP
#define ENGINE_ANALYTIC_HESTON_COS_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <complex>
#include <cstddef>
#include <functional>
#include <vector>

namespace quantModeling
{

    struct HestonCOSSettings
    {
        /// N in Fang & Oosterlee's cosine-series truncation, the fewest terms
        /// summed: convergence is exponential in N for a smooth density.
        std::size_t n_terms = 160;
        /// The range [c1 - L w, c1 + L w] with w = sqrt(c2 + sqrt(c4)),
        /// Fang & Oosterlee's (49) (#471). With w = sqrt(c2) alone, as before,
        /// a fat tail (vol of vol high next to the Feller bound, as SPY's
        /// fits have) fell outside: 1.4 % low on a 120 call, 1e-7 to 5e-7 even
        /// on ordinary parameters. The paper's L = 10 still leaves 2.2e-8 on
        /// its own T = 1 case and 5.2e-9 on Kahl-Jaeckel's; L = 12 4e-10 and
        /// 1e-10; L = 14 8e-12 and 1.4e-12, N following through tail_tolerance.
        Real truncation_L = 14.0;
        Real cumulant_step = 1e-4; ///< finite-difference step for c1 and c2 -- see heston_cos_price's doc comment
        /// N doubles from n_terms while the last term's scale, |phi(omega_N)|
        /// / omega_N^2 (a put's U_k decays as 1 / omega^2), exceeds this, up
        /// to max_terms (#471): 160 terms on ordinary parameters, 1024 where
        /// the characteristic function decays slowly (Feller violated tenfold).
        /// A price is refused where the cap leaves too much out (#851,
        /// cos_truncation_error).
        Real tail_tolerance = 1e-12;
        std::size_t max_terms = 8192;
    };

    /// The series stopped at HestonCOSSettings::max_terms too far from its sum
    /// (issue 851). A calibration takes it for a point without a value.
    struct COSSeriesNotConverged : InvalidInput
    {
        using InvalidInput::InvalidInput;
    };

    /**
     * European vanilla price under Heston via the COS method (Fang &
     * Oosterlee, "A Novel Pricing Method for European Options Based on
     * Fourier-Cosine Series Expansions", SIAM J. Sci. Comput. 31, 2008):
     * truncate the log-return domain to [a,b], replace the (unknown)
     * transition density by its Fourier-cosine series computed from the
     * (known) characteristic function, and integrate the payoff against
     * that series termwise -- exponential convergence in the number of
     * terms for a smooth density, versus the polynomial convergence of a
     * naive FFT/Carr-Madan approach.
     *
     * Deliberately prices puts directly and recovers calls via put-call
     * parity (call = put + discount_factor*(forward-strike)), per the
     * paper's own Remark 5.2: a call's payoff grows exponentially in the
     * log-forward coordinate the series is built in, which introduces a
     * cancellation error that a bounded put payoff does not suffer from.
     *
     * The truncation range [a,b] = [x + c1 - L*w, x + c1 + L*w], with
     * w = sqrt(c2 + sqrt(c4)) (the paper's (49)) and x = ln(forward/strike),
     * needs the cumulants c1, c2 and c4 of
     * the log-return distribution. Fang & Oosterlee's Appendix A gives a
     * closed form for Heston's c1 and c2 (and none at all for c4, which
     * (49) also calls for) -- but that c2 expression is long, dense, and a
     * poor candidate for hand-transcription without a second independent
     * source to check it against. Instead, c1 and c2 are estimated here by
     * central finite differences of log(phi(u)) at u=0 (phi(0)=1 always, so
     * log(phi(0))=0 exactly, and c_n = the n-th derivative of log(phi) at 0
     * divided by i^n): this is exact for whatever characteristic function
     * is actually implemented, self-consistent by construction (an error in
     * heston_log_return_characteristic_function would show up identically
     * in both the pricing sum and the range it is integrated over), and
     * generalizes to any future characteristic-function-based model reusing
     * this truncation-range logic, not just Heston. It costs four extra
     * characteristic-function evaluations per pricing call; the truncation
     * range only needs to be roughly right; L already provides a generous
     * margin.
     *
     * When |x| exceeds L*sqrt(c2) -- a short maturity or a low variance,
     * far from the money -- the range does not contain the strike. The put
     * payoff is integrated over the part of the range below the strike
     * only, and the price is floored at the intrinsic value, so the result
     * there is the intrinsic value rather than a meaningless sum.
     *
     * Throws COSSeriesNotConverged where the terms past the last one could
     * still be worth more than 1 bp of implied vol at the money
     * (cos_truncation_error): a vol of vol of 2 to 4 with Feller violated a
     * hundredfold, where max_terms are not enough (issue 851).
     */
    Real heston_cos_price(
        Real forward, Real strike, Real ttm, Real discount_factor,
        const HestonParams &params, bool is_call,
        const HestonCOSSettings &settings = {});

    /**
     * heston_cos_price for several strikes of one maturity at once -- the
     * shape a calibration asks for (a smile per maturity). The range width
     * b - a = 2 L w and the offset x - a = L w - c1 do not
     * depend on the strike, so the characteristic function is evaluated
     * once per series term and shared by every strike: only the payoff
     * coefficients U_k (which depend on a, hence on K) are per strike.
     * Returns exactly what heston_cos_price returns strike by strike.
     */
    std::vector<Real> heston_cos_prices(
        Real forward, const std::vector<Real> &strikes, Real ttm,
        Real discount_factor, const HestonParams &params, bool is_call,
        const HestonCOSSettings &settings = {});

    /// The characteristic function of a log forward return ln(F_T / F_0)
    /// at one maturity, u -> E[exp(iu ln(F_T / F_0))].
    using LogReturnCharacteristicFunction = std::function<std::complex<Real>(Real)>;

    /**
     * heston_cos_prices for any model whose log forward return has a known
     * characteristic function (the H1-HW approximation of
     * heston_hull_white_h1.hpp, Heston itself): the same range, number of
     * terms, put pricing and floor, read from `phi` instead of Heston's.
     * Without the refusal: the maturity, which gives a price error its size
     * in vol, is not known here. cos_truncation_error says what was left out.
     */
    std::vector<Real> cos_prices(const LogReturnCharacteristicFunction &phi, Real forward,
                                 const std::vector<Real> &strikes, Real discount_factor, bool is_call,
                                 const HestonCOSSettings &settings = {});

    /// The series cos_prices sums, the same for every strike: the cumulants'
    /// range and the number of terms, phi being read at omega(k), k < n_terms.
    struct COSGrid
    {
        Real c1 = 0.0;         ///< the range is ln(F / K) + c1 -/+ half_width
        Real half_width = 0.0; ///< L sqrt(c2 + sqrt(c4))
        std::size_t n_terms = 0;
        Real omega(std::size_t k) const;
    };

    /// The grid cos_prices builds from phi.
    COSGrid cos_grid(const LogReturnCharacteristicFunction &phi, const HestonCOSSettings &settings = {});

    /**
     * What the terms after the last one of `phi` (phi[k] at grid.omega(k))
     * could still add to a put, in units of strike x discount factor: an
     * estimate from above, infinite where phi is not finite (issue 851).
     *
     * A put's cosine coefficients behave as 2 / ((b - a) u^2) from the kink
     * of the payoff. Rotated by phi's phase, half of each term oscillates away
     * in the sum over k; the other half, at worst, does not. With U the last
     * u and m = |phi(U)|, |phi| falling no slower than exponentially from
     * there, at the rate l read between U / 2 and U, the rest is at most
     *
     *   1 / pi int_U^inf m e^{-l (u - U)} / u^2 du <= m / (pi U) min(1, 1 / (l U)).
     *
     * Heston's |phi| does decay so. A transform that grows again past U is not
     * seen. Derived here; measured on 40,000 random sets, it was never below
     * the error at 0.3 bp and above (WP 34 "§ #851").
     */
    Real cos_truncation_error(const COSGrid &grid, const std::vector<std::complex<Real>> &phi);

    /// cos_prices with phi already evaluated, phi[k] at grid.omega(k): for a
    /// characteristic function that solves many u at once (issue 769).
    std::vector<Real> cos_prices(const COSGrid &grid, const std::vector<std::complex<Real>> &phi, Real forward,
                                 const std::vector<Real> &strikes, Real discount_factor, bool is_call);

    /// The two halves of cos_prices(grid, phi, ...). The put prices the series
    /// sums to, which leave the no-arbitrage bounds where phi is not a
    /// characteristic function (issue 829):
    std::vector<Real> cos_unfloored_puts(const COSGrid &grid, const std::vector<std::complex<Real>> &phi, Real forward,
                                         const std::vector<Real> &strikes, Real discount_factor);
    /// the price of 1 bp of implied vol at the money, 1e-4 sqrt(T / (2 pi)),
    /// in units of strike x discount factor;
    Real one_bp_at_the_money(Real ttm);
    /// the first put outside its no-arbitrage bounds, DF (K - F)^+ and DF K, by
    /// more than one_bp_at_the_money, or puts.size(). The floor below hides it;
    std::size_t first_put_outside_its_bounds(const std::vector<Real> &puts, Real forward, const std::vector<Real> &strikes,
                                             Real ttm, Real discount_factor);
    /// and the prices asked for, by put-call parity, floored at the intrinsic value.
    std::vector<Real> cos_prices_from_puts(std::vector<Real> puts, Real forward, const std::vector<Real> &strikes,
                                           Real discount_factor, bool is_call);

} // namespace quantModeling

#endif
