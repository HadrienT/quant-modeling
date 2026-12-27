#ifndef ENGINE_PDE_PDE_FORWARD_1D_HPP
#define ENGINE_PDE_PDE_FORWARD_1D_HPP

#include "quantModeling/core/types.hpp"
#include "quantModeling/engines/pde/core/grid.hpp"
#include "quantModeling/engines/pde/pde_model_1d.hpp"

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace quantModeling::pde
{
    /// One calendar step of a theta scheme: theta = 1 implicit Euler, 0.5
    /// Crank-Nicolson. Backward, u(t0) = (I - theta h L(t0))^-1
    /// (I + (1 - theta) h L(t1)) u(t1), h = t1 - t0.
    struct PdeStep
    {
        Time t0 = 0.0, t1 = 0.0;
        Real theta = 0.5;
    };

    /**
     * @brief The steps of a forward solve over [0, max maturity], landing on
     *        every maturity: Crank-Nicolson, with Rannacher's implicit half
     *        steps (each of the first `rannacher` steps replaced by two)
     *        after t = 0, where the density starts as a Dirac, and before
     *        every maturity, where a backward solve starts from a kinked
     *        payoff. `steps` is shared between the segments in proportion
     *        to their length, `2 rannacher + 1` at least each. Each of
     *        `jumps` (the coefficients' jumps in time, their left times)
     *        becomes a step end (land_on_jumps).
     */
    std::vector<PdeStep> forward_plan(const std::vector<Time> &maturities, std::size_t steps,
                                      std::size_t rannacher = 2, const std::vector<Time> &jumps = {});

    /**
     * @brief Moves step ends onto the coefficients' jumps in time (#693):
     *        `nodes` (sorted, the first and last fixed) gets each jump in
     *        (front, back) as a node. The node nearer the jump of the two
     *        around it is moved onto it, when it is an interior node not
     *        already moved; else the jump is inserted. A jump within
     *        kJumpSegment of a node already on a jump or of an end is left
     *        to that node. The step count is kept but where two jumps fall
     *        in one step; steps next to a moved node stay within half and
     *        one and a half of their length.
     *
     * A step across a jump of the vol is first order in time whatever the
     * steps, whichever time inside it the vol is read at (#686, #693).
     */
    void land_on_jumps(std::vector<Time> &nodes, std::vector<Time> jumps);

    struct PdeForwardSettings
    {
        std::size_t space_intervals = 400;
        std::size_t time_steps = 200;
        std::size_t rannacher_steps = 2;
        /// Half-width of the domain in standard deviations of x at the last
        /// maturity, as PdeSettings1D's.
        Real domain_stddevs = 6.0;
        /// The sinh map's alpha in standard deviations, around the spot.
        Real concentration = 1.0;
        /// The sinh map's alpha on x itself, instead of `concentration`.
        std::optional<Real> alpha;
        /// [x_lo, x_hi] on ln(S/F(t)) instead of the standard deviations.
        std::optional<std::pair<Real, Real>> domain;
    };

    /**
     * @brief The forward (Fokker-Planck) solve as the exact adjoint of the
     *        backward scheme (blueprint/wp/33-pde.md §4.8; Andreasen & Huge
     *        2010, Itkin 2015, de Graaf, Kandhai & Reisinger 2016).
     *
     * p holds the probability of each node, from a Dirac at the spot. A
     * backward step is u(t0) = M u(t1) with M = A^-1 B; the forward step is
     * p(t1) = M^T p(t0) = B^T A^-T p(t0): a transposed tridiagonal solve and
     * a transposed product. Therefore, for any terminal values g on the
     * grid, sum_i p_i(T) g_i is the backward solve of g on the same grid and
     * steps (solve_backward_on_plan), to rounding. The plan lands on the
     * model's jumps in time (IPdeModel1D::time_jumps) and a step that
     * starts on one reads the model at its right time, one that ends on it
     * at its left time: each side's own vol, second order in time (#693).
     * The operator annihilates
     * 1 and e^x, the boundary rows included (linear in S: frozen), so the
     * mass and the forward are conserved to rounding: the boundary nodes
     * absorb what reaches them, as the conservative flux of Hagan et al.
     * (2014) does.
     */
    struct PdeForwardSolution
    {
        Grid1D grid;
        std::vector<Time> maturities;
        /// p[k][i]: probability of node i at maturities[k].
        std::vector<std::vector<Real>> p;
        std::vector<PdeStep> plan;

        Real mass(std::size_t k) const;
        /// sum_i p_i e^{x_i} = E[S_T] / F(T): 1 for a martingale.
        Real forward_ratio(std::size_t k) const;
    };

    PdeForwardSolution solve_forward_1d(const IPdeModel1D &model, std::vector<Time> maturities,
                                        const PdeForwardSettings &settings = {});

    /// The backward solve of the terminal values u_T (on `grid`, at time T,
    /// a step end of `plan`) over the plan's steps up to T: U(0, x) on the
    /// grid, in units of the bond to T. The adjoint of solve_forward_1d.
    std::vector<Real> solve_backward_on_plan(const IPdeModel1D &model, const Grid1D &grid,
                                             const std::vector<PdeStep> &plan, Time T, std::vector<Real> u_T);

    /// Undiscounted calls E[(S_T - K)^+] at maturities[k] for every strike,
    /// from one forward solve: F(T) sum_i p_i u_i(K), u the cell-averaged
    /// payoff (e^x - K/F(T))^+. Each equals the backward price of that call
    /// on the same grid and steps, divided by DF(T).
    std::vector<Real> forward_calls(const PdeForwardSolution &sol, const IPdeModel1D &model, std::size_t k,
                                    const std::vector<Real> &strikes);

} // namespace quantModeling::pde

#endif
