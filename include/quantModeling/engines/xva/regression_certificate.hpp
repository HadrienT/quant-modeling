#ifndef QM_ENGINES_XVA_REGRESSION_CERTIFICATE_HPP
#define QM_ENGINES_XVA_REGRESSION_CERTIFICATE_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/xva/exposure_program.hpp"
#include "quantModeling/engines/xva/future_value.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace quantModeling
{
    class ThreadPool;

    struct RegressionCertificateSettings
    {
        /// Half-width wanted for the bias, at 95 %, as a share of the
        /// regression's own exposure.
        Real target = 0.005;
        /// Samples per level of the run that plans the real one, and its
        /// finest level.
        std::size_t planning_samples = 2000;
        int planning_levels = 7;
        /// 2^max_level inner paths at most.
        int max_level = 14;
        /// Inner paths replayed at most, the planning's apart. A target out of
        /// reach is not an error: `half_width` says what was reached.
        std::uint64_t max_paths = 20'000'000;
    };

    /// What the regressions of a run add to Σ_i a_i E[D(t_i) V(t_i)^+], in the
    /// units of the weights a_i.
    struct RegressionCertificate
    {
        /// The sum with the fitted values, on the certificate's own paths:
        /// the scale of the figures below, noisier than the simulation's.
        Real exposure = 0.0;
        Real exposure_std_error = 0.0;
        /// The sum with the fitted values less the true one: subtract it from
        /// the simulation's.
        Real bias = 0.0;
        Real bias_std_error = 0.0;
        /// What averages over a finite number of inner paths may leave in
        /// `bias`: extrapolated, not subtracted.
        Real truncation = 0.0;
        /// 1.96 bias_std_error + truncation; infinite when the netting set is
        /// worth something on too few samples to say (deep out of the money):
        /// `bias` then says nothing.
        Real half_width = 0.0;
        /// Whether half_width is within 1.1 times the target asked for: the plan
        /// aims at it from variances that are estimates.
        bool reached = false;
        /// The inner paths of the levels run: 2^first_level to 2^last_level.
        int first_level = 0, last_level = 0;
        /// Paths replayed in all, the planning included.
        std::uint64_t paths = 0;
    };

    /// One trade of the netting set certified; it must be bound and fitted.
    struct CertifiedTrade
    {
        const FutureValue *value = nullptr;
        Real quantity = 1.0;
    };

    /**
     * @brief How far the regressions put a netting set's CVA from its value
     *        (issue #947; the study is WP 41 §3).
     *
     * A regression's error does not show in the simulation's error bar: the
     * same fit serves every path. Here the value of the trades it estimates
     * is averaged again, from the state of an outer path at an exposure date,
     * over 2^l inner paths of the flows still to come, X. With V̂ the fitted
     * value and V_l that average,
     *
     *   E[V̂⁺ − V⁺] = E[V̂⁺ − V_s⁺] − Σ_{l>s} E[V_l⁺ − ½(V'⁺ + V''⁺)],
     *
     * V' and V'' the averages of the two halves of the paths of V_l (the
     * antithetic correction of Giles; Haji-Ali & Spence 2023,
     * arXiv:2308.07835, eq. 5). A correction is zero unless the halves
     * disagree on the sign, so its variance falls like 2^{-3l/2} for a cost of
     * 2^l; V̂⁺ and V_s⁺ are read on the same outer path. Each sample has one
     * exposure date, drawn with probability |a_i| / Σ|a|.
     *
     * A first run measures the variances and picks the first and the last
     * level and the samples of each; its samples are not used again.
     *
     * What it certifies is the conditional expectation under the exercise
     * rule the trades hold: a rule that is not optimal is no bias here
     * (exercise_dual.hpp bounds it). The values that are a formula of the
     * state, or on nodes, count as exact.
     *
     * @param pricing the state's transitions on the grid under the pricing
     *        measure, and its deflator scale_i exp(G_i x_i).
     * @param weights a_i, one per grid date.
     * @throws InvalidInput when no trade is valued by regression, or no date
     *         has a weight.
     */
    RegressionCertificate regression_certificate(const std::vector<CertifiedTrade> &trades,
                                                 const xva::StateDynamics &pricing, const std::vector<Real> &weights,
                                                 std::uint64_t seed, const RegressionCertificateSettings &settings = {},
                                                 ThreadPool *pool = nullptr);

} // namespace quantModeling

#endif // QM_ENGINES_XVA_REGRESSION_CERTIFICATE_HPP
