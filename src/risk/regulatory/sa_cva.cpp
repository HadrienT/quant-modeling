#include "quantModeling/risk/regulatory/sa_cva.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace quantModeling::sa_cva
{

    Real credit_spread_risk_weight(ba_cva::Sector sector, ba_cva::CreditQuality quality)
    {
        const bool ig = quality == ba_cva::CreditQuality::InvestmentGrade;
        // Table 7 of MAR50.65, buckets 1 a), 1 b), 2, ..., 7.
        switch (sector)
        {
            case ba_cva::Sector::Sovereign:
                return ig ? 0.005 : 0.02;
            case ba_cva::Sector::LocalGovernment:
                return ig ? 0.01 : 0.04;
            case ba_cva::Sector::Financial:
                return ig ? 0.05 : 0.12;
            case ba_cva::Sector::BasicMaterialsEnergyIndustrials:
                return ig ? 0.03 : 0.07;
            case ba_cva::Sector::ConsumerTransportAdministrative:
                return ig ? 0.03 : 0.085;
            case ba_cva::Sector::TechnologyTelecommunications:
                return ig ? 0.02 : 0.055;
            case ba_cva::Sector::HealthCareUtilitiesProfessional:
                return ig ? 0.015 : 0.05;
            case ba_cva::Sector::Other:
                return ig ? 0.05 : 0.12;
        }
        throw InvalidInput("SA-CVA: unknown sector");
    }

    bool is_specified_currency(const std::string &currency)
    {
        static const std::array<const char *, 7> specified{"USD", "EUR", "GBP", "AUD", "CAD", "SEK", "JPY"};
        return std::find(specified.begin(), specified.end(), currency) != specified.end();
    }

    Real equity_vega_risk_weight(int bucket)
    {
        if (bucket < 1 || bucket > equity_bucket_count)
            throw InvalidInput("SA-CVA: an equity bucket is between 1 and 13");
        // MAR50.73(3): the large market-cap buckets of Table 11 are 1 to 8
        // and 12 (large-cap, advanced-economy qualified indices).
        return (bucket <= 8 || bucket == 12) ? 0.78 : 1.0;
    }

    Real equity_cross_bucket_correlation(int b, int c)
    {
        if (b < 1 || b > equity_bucket_count || c < 1 || c > equity_bucket_count)
            throw InvalidInput("SA-CVA: an equity bucket is between 1 and 13");
        if (b == c)
            return 1.0;
        // MAR50.71.
        if (b == 11 || c == 11)
            return 0.0;
        const bool index_b = b >= 12, index_c = c >= 12;
        if (index_b && index_c)
            return 0.75;
        if (index_b || index_c)
            return 0.45;
        return 0.15;
    }

    namespace
    {
        /// What a bucket brings to the cross-bucket sum (MAR50.53).
        struct Bucket
        {
            Real k = 0.0; ///< K_b, MAR50.53(1).
            Real s = 0.0; ///< S_b = Σ WS_k within [-K_b, K_b], MAR50.53(3).
        };

        Bucket bucket(Real k, Real sum_of_ws)
        {
            return {k, std::clamp(sum_of_ws, -k, k)};
        }

        /// MAR50.53(2): the cross-bucket sum, times m_CVA.
        template <class Gamma>
        Real across_buckets(const std::vector<Bucket> &buckets, Gamma gamma, Real multiplier)
        {
            if (buckets.size() == 1)
                return multiplier * buckets.front().k;
            Real sum = 0.0;
            for (std::size_t i = 0; i < buckets.size(); ++i)
            {
                sum += buckets[i].k * buckets[i].k;
                for (std::size_t j = 0; j < buckets.size(); ++j)
                    if (j != i)
                        sum += gamma(i, j) * buckets[i].s * buckets[j].s;
            }
            return multiplier * std::sqrt(std::max(sum, 0.0));
        }

        /// One bucket of a class with a single risk factor per bucket.
        struct OneFactorBucket
        {
            Real ws = 0.0;     ///< Net weighted sensitivity WS_k (MAR50.52).
            Real ws_hdg = 0.0; ///< Weighted hedge sensitivity WS_k^hdg (MAR50.51).
        };

        /// The same for buckets of one risk factor each, by their number.
        template <class Gamma>
        Real aggregate(const std::vector<std::pair<int, OneFactorBucket>> &one_factor, Gamma gamma, Real multiplier)
        {
            std::vector<Bucket> buckets;
            for (const auto &[number, b] : one_factor)
                buckets.push_back(
                    bucket(std::sqrt(b.ws * b.ws + hedging_disallowance * b.ws_hdg * b.ws_hdg), b.ws));
            return across_buckets(
                buckets, [&](std::size_t i, std::size_t j)
                { return gamma(one_factor[i].first, one_factor[j].first); },
                multiplier);
        }

        /// The delta bucket of a currency with the five tenors (MAR50.56).
        Bucket five_tenor_bucket(const std::array<Real, 5> &delta)
        {
            std::array<Real, 5> ws{};
            Real sum = 0.0, sum_of_ws = 0.0;
            for (std::size_t k = 0; k < 5; ++k)
            {
                ws[k] = interest_rate_risk_weights[k] * delta[k];
                sum_of_ws += ws[k];
            }
            for (std::size_t k = 0; k < 5; ++k)
                for (std::size_t l = 0; l < 5; ++l)
                    sum += interest_rate_correlations[k][l] * ws[k] * ws[l];
            return bucket(std::sqrt(std::max(sum, 0.0)), sum_of_ws);
        }
    } // namespace

    Capital capital(const Sensitivities &s, Real multiplier)
    {
        if (!(multiplier >= 1.0))
            throw InvalidInput("SA-CVA: the multiplier m_CVA must be >= 1");
        const auto finite = [](Real x)
        {
            if (!std::isfinite(x))
                throw InvalidInput("SA-CVA: a sensitivity is not finite");
            return x;
        };
        Capital out;

        // Interest rates: one bucket per currency, the reporting one first
        // (MAR50.54): five tenors for a specified currency (MAR50.56), a
        // parallel shift for another (MAR50.57); one vega factor each
        // (MAR50.58).
        {
            std::vector<InterestRateSensitivity> currencies{{"", s.interest_rate_delta, s.interest_rate_vega}};
            for (const InterestRateSensitivity &foreign : s.foreign_interest_rate)
            {
                if (foreign.currency.empty())
                    throw InvalidInput("SA-CVA: an interest-rate sensitivity names no currency");
                const auto same = std::find_if(currencies.begin(), currencies.end(), [&](const auto &c)
                                               { return c.currency == foreign.currency; });
                if (same == currencies.end())
                    currencies.push_back(foreign);
                else
                {
                    for (std::size_t k = 0; k < 5; ++k)
                        same->delta[k] += foreign.delta[k];
                    same->vega += foreign.vega;
                }
            }
            std::vector<Bucket> delta, vega;
            for (const InterestRateSensitivity &c : currencies)
            {
                for (const Real x : c.delta)
                    finite(x);
                if (c.currency.empty() || is_specified_currency(c.currency))
                    delta.push_back(five_tenor_bucket(c.delta));
                else
                {
                    Real parallel = 0.0;
                    for (const Real x : c.delta)
                        parallel += x;
                    const Real ws = parallel_shift_risk_weight * parallel;
                    delta.push_back(bucket(std::abs(ws), ws));
                }
                const Real ws = interest_rate_vega_risk_weight * finite(c.vega);
                vega.push_back(bucket(std::abs(ws), ws));
            }
            const auto gamma = [](std::size_t, std::size_t)
            { return interest_rate_cross_bucket_correlation; };
            out.interest_rate_delta = across_buckets(delta, gamma, multiplier);
            out.interest_rate_vega = across_buckets(vega, gamma, multiplier);
        }

        // Counterparty credit spread delta: one name, five tenors (MAR50.65).
        const Real rw = credit_spread_risk_weight(s.sector, s.quality);
        std::array<Real, 5> ws{};
        Real sum = 0.0;
        for (std::size_t k = 0; k < 5; ++k)
            ws[k] = rw * finite(s.credit_spread_delta[k]);
        for (std::size_t k = 0; k < 5; ++k)
            for (std::size_t l = 0; l < 5; ++l)
                sum += (k == l ? 1.0 : credit_spread_tenor_correlation) * ws[k] * ws[l];
        out.credit_spread_delta = multiplier * std::sqrt(std::max(sum, 0.0));

        // FX: one bucket per currency, one risk factor per bucket
        // (MAR50.59, 50.61, 50.62); the hedge nets against the CVA (MAR50.52).
        {
            std::map<std::string, int> index;
            std::vector<std::pair<int, OneFactorBucket>> delta, vega;
            for (const FxSensitivity &f : s.fx)
            {
                if (f.currency.empty())
                    throw InvalidInput("SA-CVA: an FX sensitivity names no currency");
                const auto [it, added] = index.emplace(f.currency, static_cast<int>(delta.size()));
                if (added)
                {
                    delta.emplace_back(it->second, OneFactorBucket{});
                    vega.emplace_back(it->second, OneFactorBucket{});
                }
                OneFactorBucket &d = delta[it->second].second;
                OneFactorBucket &v = vega[it->second].second;
                d.ws += fx_delta_risk_weight * (finite(f.delta) - finite(f.delta_hedge));
                d.ws_hdg += fx_delta_risk_weight * f.delta_hedge;
                v.ws += fx_vega_risk_weight * (finite(f.vega) - finite(f.vega_hedge));
                v.ws_hdg += fx_vega_risk_weight * f.vega_hedge;
            }
            const auto gamma = [](int, int)
            { return fx_cross_bucket_correlation; };
            out.fx_delta = aggregate(delta, gamma, multiplier);
            out.fx_vega = aggregate(vega, gamma, multiplier);
        }

        // Equity: the buckets of Table 11, one risk factor each
        // (MAR50.70 to 50.73).
        {
            std::map<int, std::size_t> index;
            std::vector<std::pair<int, OneFactorBucket>> delta, vega;
            for (const EquitySensitivity &e : s.equity)
            {
                const Real rw_vega = equity_vega_risk_weight(e.bucket); // validates the bucket
                const Real rw_delta = equity_delta_risk_weights[static_cast<std::size_t>(e.bucket - 1)];
                const auto [it, added] = index.emplace(e.bucket, delta.size());
                if (added)
                {
                    delta.emplace_back(e.bucket, OneFactorBucket{});
                    vega.emplace_back(e.bucket, OneFactorBucket{});
                }
                OneFactorBucket &d = delta[it->second].second;
                OneFactorBucket &v = vega[it->second].second;
                d.ws += rw_delta * (finite(e.delta) - finite(e.delta_hedge));
                d.ws_hdg += rw_delta * e.delta_hedge;
                v.ws += rw_vega * (finite(e.vega) - finite(e.vega_hedge));
                v.ws_hdg += rw_vega * e.vega_hedge;
            }
            out.equity_delta = aggregate(delta, equity_cross_bucket_correlation, multiplier);
            out.equity_vega = aggregate(vega, equity_cross_bucket_correlation, multiplier);
        }
        return out;
    }

} // namespace quantModeling::sa_cva
