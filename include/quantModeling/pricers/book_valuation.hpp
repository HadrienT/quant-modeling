#ifndef PRICERS_BOOK_VALUATION_HPP
#define PRICERS_BOOK_VALUATION_HPP

#include "quantModeling/core/types.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/**
 * @file
 * @brief Values a book of listed equity derivatives (#566): European and
 *        American options and index futures, for an execution service that
 *        calls the library in process (quant-trading, docs/book_valuation.md).
 *
 * Orchestration only, in the pricers layer: each position goes to an existing
 * pricer (the registry's Black-Scholes analytic and Andersen-Lake-Offengenden
 * engines, the 1D PDE adapter for cash dividends, the forward curve for a
 * future); nothing here prices a payoff itself. Per position: the mark, the
 * implied vol and the method; greeks per unit and in dollars; a full
 * revaluation on a spot x vol grid and on named scenarios. Per underlying and
 * for the book: the dollar sums.
 *
 * Deterministic: each position is valued on its own, in any thread, and the
 * sums are taken in the positions' order afterwards, so the numbers are the
 * same bit for bit whatever `threads`.
 */
namespace quantModeling::book
{
    /// A cash dividend: the spot drops by `amount` at `time` (years from the
    /// valuation instant), whatever its level.
    struct CashDividend
    {
        Time time = 0.0;
        Real amount = 0.0;
    };

    /// The market of one underlying on the valuation day.
    struct Underlying
    {
        std::string key;
        Real spot = 0.0;
        /// Continuously compounded zero rates on `rate_times` (linear in
        /// the zero rate, flat outside); the flat `rate` when empty. A
        /// position reads the zero rate to its expiry.
        Real rate = 0.0;
        std::vector<Time> rate_times;
        std::vector<Real> zero_rates;
        /// Continuous dividend yield (repo included).
        Real dividend_yield = 0.0;
        /// Known cash dividends, by increasing time.
        std::vector<CashDividend> dividends;
        /// The implied vol of a position without a mark: the surface when
        /// given (vols[e * strikes + k] at vol_expiries[e], vol_strikes[k];
        /// linear in the strike, flat beyond, linear in total variance between
        /// expiries, flat vol outside), else the flat `vol` (0: none).
        Real vol = 0.0;
        std::vector<Time> vol_expiries;
        std::vector<Real> vol_strikes;
        std::vector<Real> vols;
    };

    enum class PositionKind
    {
        Option,
        Future
    };

    struct Position
    {
        std::string key;
        std::string underlying;
        PositionKind kind = PositionKind::Option;
        bool is_call = true;
        Real strike = 0.0;
        /// Years from the valuation instant to the settlement instant.
        Time expiry = 0.0;
        bool american = false;
        Real multiplier = 1.0;
        Real quantity = 0.0;
        /// The market premium per unit: the implied vol is the one that
        /// reprices it with the position's own pricer.
        std::optional<Real> mark;
        /// An implied vol given outright (before the mark and the surface).
        std::optional<Real> vol;
    };

    /// A named scenario: relative spot shocks (-0.1 is -10 %) and absolute
    /// vol shocks (0.05 is +5 vol points), per underlying when listed, the
    /// common ones otherwise.
    struct Scenario
    {
        std::string name;
        Real spot_shock = 0.0;
        Real vol_shock = 0.0;
        std::map<std::string, Real> spot_shocks;
        std::map<std::string, Real> vol_shocks;
    };

    struct Settings
    {
        /// Threads the positions are shared between; the numbers do not
        /// depend on it.
        int threads = 1;
        /// The PDE's grid (cash dividends). On American options with
        /// quarterly dividends the price moves by about 1e-5 of itself from
        /// 400 x 200 to 800 x 400 and by 3e-6 from 800 x 400 to 1600 x 800.
        int pde_space_steps = 800;
        int pde_time_steps = 400;
    };

    struct Request
    {
        std::vector<Underlying> underlyings;
        std::vector<Position> positions;
        /// The grid: relative spot shocks x absolute vol shocks.
        std::vector<Real> grid_spot_shocks;
        std::vector<Real> grid_vol_shocks;
        std::vector<Scenario> scenarios;
        Settings settings;
    };

    /// The lowest vol a position is valued at (0.1 vol point): a shocked vol
    /// is floored here and the implied-vol search starts here (the
    /// Andersen-Lake-Offengenden engine returns NaN below about 3e-4, #612).
    inline constexpr Real kMinVol = 1e-3;

    /// Dollar risks of a position or a sum of positions (quantity x
    /// multiplier included). The share figures add up within one underlying
    /// only.
    struct DollarRisk
    {
        Real value = 0.0;              ///< price x quantity x multiplier
        Real delta_shares = 0.0;       ///< underlying-equivalent units
        Real delta_dollars = 0.0;      ///< delta_shares x spot
        Real gamma_shares_1pct = 0.0;  ///< change of delta_shares for a +1 % move
        Real gamma_dollars_1pct = 0.0; ///< gamma_shares_1pct x spot
        Real vega_dollars = 0.0;       ///< per vol point
        Real theta_dollars = 0.0;      ///< per calendar day
    };

    struct PositionResult
    {
        std::string key, underlying;
        /// "black_scholes_analytic", "american_alo", "pde_cash_dividends" or
        /// "forward" (a future), and the pricer's own diagnostics.
        std::string method, diagnostics;
        Time time_to_expiry = 0.0;
        Real rate = 0.0;    ///< zero rate to expiry
        Real forward = 0.0; ///< the underlying's forward at expiry
        /// Per unit: price, implied vol, and where the vol came from
        /// ("given", "mark", "surface", "flat"; "none" for a future).
        Real price = 0.0, implied_vol = 0.0;
        std::string vol_source;
        /// Per unit: delta per point of the underlying, gamma per point
        /// squared, vega per vol point (0.01), theta per calendar day
        /// (dV/dt / 365 at fixed spot and vol).
        Real delta = 0.0, gamma = 0.0, vega = 0.0, theta = 0.0;
        /// The PDE's estimate of its own discretisation error (absent for
        /// the closed forms).
        std::optional<Real> discretisation_bias;
        DollarRisk dollars;
        /// Per-unit prices on the grid, spot-major: [i * vol_shocks + j].
        std::vector<Real> grid_prices;
        /// Dollar P&L on the grid and on each scenario, against `price`.
        std::vector<Real> grid_pnl;
        std::vector<Real> scenario_prices;
        std::vector<Real> scenario_pnl;
    };

    struct AggregateResult
    {
        std::string key; ///< the underlying ("" for the book)
        Real spot = 0.0;
        DollarRisk dollars;
        std::vector<Real> grid_pnl;
        std::vector<Real> scenario_pnl;
    };

    struct Result
    {
        std::vector<PositionResult> positions;    ///< in the request's order
        std::vector<AggregateResult> underlyings; ///< sorted by key
        AggregateResult total;
    };

    /// @throws InvalidInput naming the position or underlying at fault: the
    ///         book is valued whole or not at all.
    Result value_book(const Request &request);

    /// The request as canonical JSON (keys in a fixed order, every number
    /// printed with 17 significant digits, so that reading it back gives the
    /// same doubles): what a replay record stores.
    std::string canonical_request(const Request &request);

    /// FNV-1a, 64 bits, as 16 hex digits: an identity of a canonical
    /// request, not a cryptographic digest.
    std::string fnv1a64_hex(std::string_view text);

    /// Seconds since the Unix epoch of an ISO-8601 instant
    /// ("YYYY-MM-DDTHH:MM[:SS[.fff]]" followed by "Z" or "+HH:MM"/"-HH:MM").
    double utc_seconds(const std::string &iso);

    /// Seconds since the Unix epoch of a wall-clock time in New York
    /// (US Eastern, daylight saving from the second Sunday of March to the
    /// first Sunday of November): `time` is "AM" (09:30, the open, the
    /// special opening quotation of AM-settled index options), "PM" (16:00,
    /// the close) or "HH:MM".
    double new_york_seconds(const std::string &date, const std::string &time);

    /// ACT/365 years between two instants in seconds.
    inline Time year_fraction(double from_seconds, double to_seconds)
    {
        return (to_seconds - from_seconds) / (365.0 * 86400.0);
    }

} // namespace quantModeling::book

#endif
