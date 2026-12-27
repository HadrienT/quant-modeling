#ifndef QM_ENGINES_MC_VARIANCE_RISKS_CRN_HPP
#define QM_ENGINES_MC_VARIANCE_RISKS_CRN_HPP

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "quantModeling/core/types.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/pricers/context.hpp"
#include "quantModeling/scripting/script_model_factory.hpp"

namespace quantModeling
{
    class ThreadPool;

    /**
     * @brief Bump sizes of variance_parameter_risks_crn: relative for v0,
     *        kappa, theta and xi (h = rel * |p|), absolute for rho.
     *
     * Chosen by the measured bias / noise trade-off of issue #311
     * (benchmarks/heston_crn_bumps.cpp, blueprint/wp/17-aad.md §13.3): below
     * Feller the per-path difference quotient of a full-truncation Euler
     * path grows as the bump shrinks (sqrt(v) is not Lipschitz at 0), so the
     * error grows about as 1 / h on SPY's fit (Feller ratio 0.13: 1.1 at
     * 10 %, 10.4 at 1 %, 66 at 0.1 % on dP/dv0 = 24.3, 65 536 points),
     * while the central difference's own bias falls as h^2 (at 10 %: at
     * most 0.05 % of the derivative for v0, kappa, theta, xi, 0.4 % for rho,
     * under a tenth of the error at 65 536 points, a sixth at a million).
     */
    struct VarianceBumpSizes
    {
        double v0 = 0.1;
        double kappa = 0.1;
        double theta = 0.1;
        double xi = 0.1;
        double rho = 0.1; ///< absolute; at most half the room left to +-1
    };

    /// The risks variance_parameter_risks_crn returns.
    struct CrnBumpRisks
    {
        std::vector<std::string> labels; ///< v0, kappa, theta, xi, rho
        std::vector<Real> values;
        std::vector<Real> std_errors;
        std::vector<Real> bumps; ///< the absolute bump h of each parameter
        int pricings = 0;        ///< the extra pricings it took (2 per parameter)
        std::string device;      ///< where the bumped pricings ran
    };

    /**
     * @brief Heston / SLV risks to v0, kappa, theta, xi, rho by central
     *        finite differences with common random numbers (issue #311).
     *
     * For when the pathwise (AAD) estimator of these risks has infinite
     * variance: below the Feller condition 2 kappa theta < xi^2
     * (scripting::withhold_variance_parameter_risks). Each parameter is
     * priced at p + h and p - h by the plain engine on the same Sobol RQMC
     * replicates (settings.mc_seed, settings.mc_rqmc_batches), so replicate
     * b's difference (P_b(p+h) - P_b(p-h)) / 2h is an unbiased estimate of
     * the central difference, the replicates are i.i.d., and the error is
     * their spread. Under SLV the leverage is held, as the adjoint does.
     *
     * The bumped runs step the variance by spec.variance_scheme at
     * spec.max_dt. They are prices, so QE will do: at the steps chosen for
     * QE, full-truncation Euler can give a long-run variance risk of the
     * wrong sign (issue #888). They take
     * settings' paths, seed, replicates, device and GPUs; the
     * sampler is Sobol RQMC whatever settings say (replicates are what
     * pairs the runs), with no multilevel, no bias estimate, no control
     * variate and no importance sampling. An early-exercise product keeps
     * the exercise rule it carries (the envelope argument, as the adjoint).
     *
     * nullopt, with `why`, when the model is neither Heston nor SLV or when
     * a run gives no replicates (more draws per path than the Sobol
     * dimensions).
     */
    std::optional<CrnBumpRisks> variance_parameter_risks_crn(const ScriptedProduct<Real> &product,
                                                             const scripting::ScriptModelSpec &spec,
                                                             const PricingSettings &settings, ThreadPool *pool,
                                                             std::string &why,
                                                             const VarianceBumpSizes &bumps = {});

} // namespace quantModeling

#endif // QM_ENGINES_MC_VARIANCE_RISKS_CRN_HPP
