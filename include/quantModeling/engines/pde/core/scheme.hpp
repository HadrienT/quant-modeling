#ifndef ENGINE_PDE_CORE_SCHEME_HPP
#define ENGINE_PDE_CORE_SCHEME_HPP

namespace quantModeling
{
    /// Time stepping of the PDE engines (blueprint/wp/33-pde.md §4.4),
    /// measured on 2026-12-05:
    /// - European vanillas and digitals: the same price and gamma errors
    ///   (second order, no oscillation in gamma over +-2 standard
    ///   deviations, T down to 0.02), TR-BDF2 at twice the cost (1.0 ms
    ///   against 1.9 ms at 400 x 200);
    /// - Americans: the exercise boundary leaves Crank-Nicolson's error to
    ///   time (order about 1.5); it needs 4 times TR-BDF2's steps to match
    ///   it, so at equal cost TR-BDF2 is 1.5 to 2 times more accurate.
    enum class PdeScheme
    {
        /// TR-BDF2 when the product has continuous early exercise,
        /// Crank-Nicolson with Rannacher otherwise (the measurements above).
        Auto,
        /// Crank-Nicolson, its first steps after maturity replaced by
        /// implicit Euler half steps (Rannacher 1984; Giles & Carter 2006).
        CrankNicolsonRannacher,
        /// TR-BDF2 (Bank et al. 1985; Le Floc'h 2014): L-stable, second
        /// order, no start-up needed.
        TrBdf2
    };
} // namespace quantModeling

#endif
