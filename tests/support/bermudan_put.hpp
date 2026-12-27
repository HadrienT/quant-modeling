#ifndef QM_TESTS_SUPPORT_BERMUDAN_PUT_HPP
#define QM_TESTS_SUPPORT_BERMUDAN_PUT_HPP

// A Bermudan put with n equally spaced exercise dates, the last one the
// maturity (Longstaff & Schwartz 2001's "50 exercise dates a year"), as a
// script with exercise(), and its exact value by backward induction on the
// Black-Scholes transition density (issue #488): the oracle of the dual
// bound, which bounds the Bermudan the script writes, not the American.
//
// The dates sit on a day count of kDaysPerYear days a year, so that 25, 50
// and 100 dates a year are whole days apart (the calendar dates are labels).

#include "quantModeling/core/date.hpp"
#include "quantModeling/market/conventions.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace quantModeling::test_support
{
    /// ACT/kDaysPerYear: one year is kDaysPerYear days.
    class BermudanDays final : public DayCounter
    {
      public:
        static constexpr int kDaysPerYear = 4000;
        const char *name() const noexcept override { return "Actual/4000 (tests)"; }
        long day_count(const Date &s, const Date &e) const override { return e - s; }
        Time year_fraction(const Date &s, const Date &e) const override
        {
            return static_cast<Time>(e - s) / static_cast<Time>(kDaysPerYear);
        }
        static const BermudanDays &instance()
        {
            static const BermudanDays d;
            return d;
        }
    };

    inline Date bermudan_valuation()
    {
        return Date::from_iso("2026-06-01");
    }

    /// `holder`: the holder's put (exercise()); otherwise the issuer's side
    /// of it (call(), every flow negated): worth minus the put.
    inline std::string bermudan_put_script(double K, double T, int dates, bool holder = true)
    {
        const int span = static_cast<int>(std::lround(T * BermudanDays::kDaysPerYear));
        std::ostringstream s;
        s.precision(17);
        const Date v = bermudan_valuation();
        for (int k = 1; k < dates; ++k)
        {
            const int day = static_cast<int>((static_cast<long long>(k) * span) / dates);
            s << (v + day).to_iso() << "\n";
            if (holder)
                s << "    if spot() < " << K << " and exercise(spot() / " << K << ") then\n"
                  << "        pays " << K << " - spot()\n";
            else
                s << "    if spot() < " << K << " and call(spot() / " << K << ") then\n"
                  << "        pays spot() - " << K << "\n";
            s << "        done = 1\n    endIf\n";
        }
        s << (v + span).to_iso() << "\n    if done = 0 then\n"
          << (holder ? "        pays max(" : "        pays 0 - max(") << K << " - spot(), 0)\n    endIf\n";
        return s.str();
    }

    /**
     * @brief The Bermudan put's value, exercisable at `times` (increasing,
     *        the last one the maturity): backward induction on a log-spot
     *        grid, each step the exact log-normal transition integrated by
     *        the trapezoidal rule (spectrally accurate on the smooth density;
     *        the exercise boundary's kink costs O(h^2)), the last step the
     *        European put in closed form.
     */
    inline double bermudan_put_value(double S, double K, double r, double sigma, const std::vector<double> &times,
                                     int points_per_sd = 24)
    {
        double min_dt = times.front();
        for (std::size_t i = 1; i < times.size(); ++i)
            min_dt = std::min(min_dt, times[i] - times[i - 1]);
        const double T = times.back();
        const double h = sigma * std::sqrt(min_dt) / points_per_sd;
        double max_dt = times.front();
        for (std::size_t i = 1; i < times.size(); ++i)
            max_dt = std::max(max_dt, times[i] - times[i - 1]);
        const double half = 9.0 * sigma * std::sqrt(T) + std::abs(r) * T + 10.0 * sigma * std::sqrt(max_dt);
        const int m = static_cast<int>(std::ceil(half / h));
        const double x0 = std::log(S);
        const int n = 2 * m + 1;
        std::vector<double> x(n), V(n), C(n), w;
        for (int i = 0; i < n; ++i)
        {
            x[i] = x0 + (i - m) * h;
            V[i] = std::max(K - std::exp(x[i]), 0.0);
        }
        const double pi = 3.14159265358979323846;
        // The last step is the European put over it, in closed form: the
        // payoff's kink at the strike is not integrated on the grid.
        const auto european = [&](double spot, double dt)
        {
            const double sd = sigma * std::sqrt(dt);
            const double d1 = (std::log(spot / K) + (r + 0.5 * sigma * sigma) * dt) / sd, d2 = d1 - sd;
            const auto N = [](double z)
            { return 0.5 * std::erfc(-z / std::sqrt(2.0)); };
            return K * std::exp(-r * dt) * N(-d2) - spot * N(-d1);
        };
        const int last = static_cast<int>(times.size()) - 1;
        const double last_dt = times[last] - (last > 0 ? times[last - 1] : 0.0);
        if (last == 0)
            return european(S, last_dt);
        for (int i = 0; i < n; ++i)
            V[i] = std::max(european(std::exp(x[i]), last_dt), std::max(K - std::exp(x[i]), 0.0));
        for (int step = last - 1; step >= 0; --step)
        {
            const double dt = times[step] - (step > 0 ? times[step - 1] : 0.0);
            const double sd = sigma * std::sqrt(dt), drift = (r - 0.5 * sigma * sigma) * dt;
            const int band = static_cast<int>(std::ceil(10.0 * sd / h)) + 1;
            w.assign(2 * band + 1, 0.0);
            const double disc = std::exp(-r * dt);
            for (int d = -band; d <= band; ++d)
            {
                const double z = (d * h - drift) / sd;
                w[d + band] = disc * h * std::exp(-0.5 * z * z) / (sd * std::sqrt(2.0 * pi));
            }
            for (int i = 0; i < n; ++i)
            {
                double c = 0.0;
                const int lo = std::max(-band, -i), hi = std::min(band, n - 1 - i);
                for (int d = lo; d <= hi; ++d)
                    c += w[d + band] * V[i + d];
                C[i] = c;
            }
            for (int i = 0; i < n; ++i)
                V[i] = step > 0 ? std::max(C[i], std::max(K - std::exp(x[i]), 0.0)) : C[i];
        }
        return V[m];
    }

    /// `dates` equally spaced exercise dates, the last one the maturity.
    inline double bermudan_put_value(double S, double K, double r, double sigma, double T, int dates,
                                     int points_per_sd = 24)
    {
        std::vector<double> times(static_cast<std::size_t>(dates));
        for (int k = 1; k <= dates; ++k)
            times[static_cast<std::size_t>(k - 1)] = T * k / dates;
        return bermudan_put_value(S, K, r, sigma, times, points_per_sd);
    }
} // namespace quantModeling::test_support

#endif // QM_TESTS_SUPPORT_BERMUDAN_PUT_HPP
