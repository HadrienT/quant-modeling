#include "quantModeling/pricers/adapters/forward_sabr.hpp"

#include "quantModeling/core/types.hpp"
#include "quantModeling/models/equity/sabr.hpp"
#include "quantModeling/models/equity/sabr_pde_2d.hpp"

#include <cmath>
#include <cstdio>
#include <string>

namespace quantModeling
{
    namespace
    {
        void check(const ForwardOptionSABRInput &in)
        {
            if (!(in.expiry > 0.0))
                throw InvalidInput("ForwardOption under SABR: the expiry must be > 0");
            if (!(in.forward + in.shift > 0.0) || !(in.strike + in.shift > 0.0))
                throw InvalidInput("ForwardOption under SABR: forward + shift and strike + shift must be > 0");
            if (!(in.numeraire > 0.0))
                throw InvalidInput("ForwardOption under SABR: the numeraire (discount factor or annuity) must be > 0");
            if (!(in.sabr.alpha > 0.0) || in.sabr.beta < 0.0 || in.sabr.beta > 1.0 || !(std::abs(in.sabr.rho) < 1.0) ||
                in.sabr.nu < 0.0)
                throw InvalidInput("ForwardOption under SABR: needs alpha > 0, beta in [0, 1], |rho| < 1, nu >= 0");
        }

        /// The value of the option from its undiscounted call: the put by
        /// parity, C - P = F - K on the forward (the shift cancels).
        Real value_from_call(const ForwardOptionSABRInput &in, Real undiscounted_call)
        {
            const Real payoff = in.is_call ? undiscounted_call : undiscounted_call - (in.forward - in.strike);
            return in.notional * in.numeraire * payoff;
        }

        Real hagan_vol(const ForwardOptionSABRInput &in)
        {
            return sabr_implied_vol(in.forward + in.shift, in.strike + in.shift, in.expiry, in.sabr);
        }
    } // namespace

    PricingResult price_forward_option_sabr_analytic(const ForwardOptionSABRInput &in)
    {
        check(in);
        const Real vol = hagan_vol(in);
        const Real call = black76_call_price(in.forward + in.shift, in.strike + in.shift, in.expiry, vol, 1.0);
        PricingResult r;
        r.npv = value_from_call(in, call);
        char buf[160];
        std::snprintf(buf, sizeof buf, "SABR, Hagan et al. 2002's expansion: Black vol %.4f%% on the shifted forward",
                      100.0 * vol);
        r.diagnostics = buf;
        return r;
    }

    PricingResult price_forward_option_sabr_pde(const ForwardOptionSABRInput &in)
    {
        check(in);
        const Real F = in.forward + in.shift, K = in.strike + in.shift;
        const auto solved = sabr_pde_2d_prices(F, in.expiry, in.sabr, {K}, in.pde);
        const Real call = solved.call_prices.at(0);
        PricingResult r;
        r.npv = value_from_call(in, call);
        // The PDE's Black vol next to Hagan's: their gap is Hagan's expansion
        // error at this point, which grows with nu^2 T (issue #500).
        const Real pde_vol = black76_implied_vol(call, F, K, in.expiry, 1.0);
        const Real hagan = hagan_vol(in);
        char buf[320];
        std::snprintf(buf, sizeof buf,
                      "SABR, 2D PDE in (F, ln alpha), modified Craig-Sneyd, grid %zu x %zu x %zu steps: Black vol "
                      "%.4f%% on the shifted forward, Hagan 2002 %.4f%% (%+.1f bp)",
                      in.pde.x_intervals, in.pde.y_intervals, in.pde.time_steps, 100.0 * pde_vol, 100.0 * hagan,
                      1e4 * (hagan - pde_vol));
        r.diagnostics = buf;
        return r;
    }

} // namespace quantModeling
