#ifndef EQUITY_JUMP_DIFFUSION_HPP
#define EQUITY_JUMP_DIFFUSION_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/base.hpp"
#include "quantModeling/models/equity/heston.hpp"

#include <cmath>
#include <string>

namespace quantModeling
{

    /**
     * @brief Compound-Poisson log-jumps: at rate `intensity`, each jump
     *        multiplies the spot by Y, ln Y ~ N(mean, vol^2) (Merton 1976).
     *
     * The compensator lambda (E[Y] - 1) = lambda (e^{mean + vol^2 / 2} - 1)
     * comes off the drift, so that the discounted spot stays a martingale.
     */
    struct LogNormalJumps
    {
        Real intensity = 0.0; ///< lambda, jumps per year
        Real mean = 0.0;      ///< mean of ln Y
        Real vol = 0.0;       ///< standard deviation of ln Y

        Real compensator() const { return intensity * std::expm1(mean + 0.5 * vol * vol); }
    };

    /**
     * @brief Bates (1996): Heston's stochastic variance plus log-normal jumps,
     *        for the analytic engines (models/equity/heston.hpp's parameters).
     *
     *   dS/S = (r - q - lambda k) dt + sqrt(v) dW1 + dJ
     *   dv   = kappa (theta - v) dt + xi sqrt(v) dW2,  dW1 dW2 = rho dt
     *
     * With no jumps (intensity 0) it is Heston. The rates are flat and
     * continuously compounded. BatesSimModel is the same model for the
     * simulation engines.
     */
    struct BatesModel final : public IModel
    {
        Real spot;
        Real rate;
        Real dividend;
        HestonParams heston;
        LogNormalJumps jumps;

        BatesModel(Real s0, Real r, Real q, const HestonParams &p, const LogNormalJumps &j = {})
            : spot(s0), rate(r), dividend(q), heston(p), jumps(j)
        {
            if (!(s0 > 0.0))
                throw InvalidInput("BatesModel: spot must be > 0");
            if (!(p.v0 >= 0.0) || !(p.theta >= 0.0))
                throw InvalidInput("BatesModel: v0 and theta must be >= 0");
            if (!(p.kappa > 0.0) || !(p.xi > 0.0))
                throw InvalidInput("BatesModel: kappa and xi must be > 0");
            if (!(std::abs(p.rho) <= 1.0))
                throw InvalidInput("BatesModel: rho must lie in [-1, 1]");
            if (!(j.intensity >= 0.0) || !(j.vol >= 0.0))
                throw InvalidInput("BatesModel: the jump intensity and vol must be >= 0");
        }

        std::string model_name() const noexcept override
        {
            return jumps.intensity > 0.0 ? "BatesModel" : "BatesModel (Heston, no jumps)";
        }
    };

    /**
     * @brief Merton (1976) jump-diffusion for the analytic engines: a flat
     *        diffusion vol plus log-normal jumps.
     *
     *   dS/S = (r - q - lambda k) dt + sigma dW + dJ
     *
     * MertonJumpDiffusionSimModel is the same model for the simulation
     * engines.
     */
    struct MertonJumpDiffusionModel final : public IModel
    {
        Real spot;
        Real rate;
        Real dividend;
        Real sigma;
        LogNormalJumps jumps;

        MertonJumpDiffusionModel(Real s0, Real r, Real q, Real vol, const LogNormalJumps &j)
            : spot(s0), rate(r), dividend(q), sigma(vol), jumps(j)
        {
            if (!(s0 > 0.0))
                throw InvalidInput("MertonJumpDiffusionModel: spot must be > 0");
            if (!(vol >= 0.0))
                throw InvalidInput("MertonJumpDiffusionModel: vol must be >= 0");
            if (!(j.intensity >= 0.0) || !(j.vol >= 0.0))
                throw InvalidInput("MertonJumpDiffusionModel: the jump intensity and vol must be >= 0");
        }

        std::string model_name() const noexcept override { return "MertonJumpDiffusionModel"; }
    };

} // namespace quantModeling

#endif
