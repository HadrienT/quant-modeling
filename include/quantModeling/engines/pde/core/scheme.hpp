#ifndef ENGINE_PDE_CORE_SCHEME_HPP
#define ENGINE_PDE_CORE_SCHEME_HPP

namespace quantModeling
{
    /// Time stepping of the PDE engines (blueprint/wp/33-pde.md §4.4).
    /// Measured on 2026-12-05 on European vanillas: the same price and gamma
    /// errors (second order, no oscillation in gamma over +-2 standard
    /// deviations, T down to 0.02), TR-BDF2 at twice the cost (1.0 ms
    /// against 1.9 ms at 400 x 200). Crank-Nicolson with Rannacher is the
    /// default; Americans (P1) are to be measured again.
    enum class PdeScheme
    {
        /// Crank-Nicolson, its first steps after maturity replaced by
        /// implicit Euler half steps (Rannacher 1984; Giles & Carter 2006).
        CrankNicolsonRannacher,
        /// TR-BDF2 (Bank et al. 1985; Le Floc'h 2014): L-stable, second
        /// order, no start-up needed.
        TrBdf2
    };
} // namespace quantModeling

#endif
