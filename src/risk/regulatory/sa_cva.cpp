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

    Real credit_index_risk_weight(ba_cva::CreditQuality quality)
    {
        // Table 7 of MAR50.65, bucket 8.
        return quality == ba_cva::CreditQuality::InvestmentGrade ? 0.015 : 0.05;
    }

    int credit_spread_bucket(ba_cva::Sector sector)
    {
        // Table 5 of MAR50.63.
        switch (sector)
        {
            case ba_cva::Sector::Sovereign:
            case ba_cva::Sector::LocalGovernment:
                return 1;
            case ba_cva::Sector::Financial:
                return 2;
            case ba_cva::Sector::BasicMaterialsEnergyIndustrials:
                return 3;
            case ba_cva::Sector::ConsumerTransportAdministrative:
                return 4;
            case ba_cva::Sector::TechnologyTelecommunications:
                return 5;
            case ba_cva::Sector::HealthCareUtilitiesProfessional:
                return 6;
            case ba_cva::Sector::Other:
                return 7;
        }
        throw InvalidInput("SA-CVA: unknown sector");
    }

    Real credit_spread_cross_bucket_correlation(int b, int c)
    {
        if (b < 1 || b > credit_spread_bucket_count || c < 1 || c > credit_spread_bucket_count)
            throw InvalidInput("SA-CVA: a credit spread bucket is between 1 and 8");
        // Table 6 of MAR50.64, above the diagonal.
        static constexpr Real gamma[8][8] = {
            {1.00, 0.10, 0.20, 0.25, 0.20, 0.15, 0.00, 0.45},
            {0.00, 1.00, 0.05, 0.15, 0.20, 0.05, 0.00, 0.45},
            {0.00, 0.00, 1.00, 0.20, 0.25, 0.05, 0.00, 0.45},
            {0.00, 0.00, 0.00, 1.00, 0.25, 0.05, 0.00, 0.45},
            {0.00, 0.00, 0.00, 0.00, 1.00, 0.05, 0.00, 0.45},
            {0.00, 0.00, 0.00, 0.00, 0.00, 1.00, 0.00, 0.45},
            {0.00, 0.00, 0.00, 0.00, 0.00, 0.00, 1.00, 0.00},
            {0.00, 0.00, 0.00, 0.00, 0.00, 0.00, 0.00, 1.00},
        };
        return gamma[std::min(b, c) - 1][std::max(b, c) - 1];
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

        /// MAR50.53(1) for one risk factor.
        Bucket one_factor_bucket(Real risk_weight, Real cva, Real hedge)
        {
            const Real ws = risk_weight * (cva - hedge), ws_hdg = risk_weight * hedge;
            // Without a hedge the value of the text itself, with no rounding.
            return bucket(ws_hdg == 0.0 ? std::abs(ws) : std::sqrt(ws * ws + hedging_disallowance * ws_hdg * ws_hdg),
                          ws);
        }

        /// The delta bucket of a currency with the five tenors (MAR50.56).
        Bucket five_tenor_bucket(const std::array<Real, 5> &delta, const std::array<Real, 5> &hedge)
        {
            std::array<Real, 5> ws{};
            Real sum = 0.0, sum_of_ws = 0.0, disallowed = 0.0;
            for (std::size_t k = 0; k < 5; ++k)
            {
                ws[k] = interest_rate_risk_weights[k] * (delta[k] - hedge[k]);
                sum_of_ws += ws[k];
                const Real ws_hdg = interest_rate_risk_weights[k] * hedge[k];
                disallowed += ws_hdg * ws_hdg;
            }
            for (std::size_t k = 0; k < 5; ++k)
                for (std::size_t l = 0; l < 5; ++l)
                    sum += interest_rate_correlations[k][l] * ws[k] * ws[l];
            return bucket(std::sqrt(std::max(sum, 0.0) + hedging_disallowance * disallowed), sum_of_ws);
        }

        /// One name of the counterparty credit spreads, or one index: its five
        /// tenors (MAR50.65).
        struct CreditName
        {
            std::string name, series;
            bool index = false;
            bool related = false; ///< To the counterparty, or the counterparty.
            ba_cva::Sector sector = ba_cva::Sector::Other;
            ba_cva::CreditQuality quality = ba_cva::CreditQuality::HighYieldOrNotRated;
            std::array<Real, 5> cva{}, hedge{};

            int bucket() const { return index ? credit_spread_bucket_count : credit_spread_bucket(sector); }
            Real risk_weight() const
            {
                return index ? credit_index_risk_weight(quality) : credit_spread_risk_weight(sector, quality);
            }
        };

        /// ρ_name × ρ_quality of two entries of one bucket (MAR50.65).
        Real credit_correlation(const CreditName &a, const CreditName &b)
        {
            if (&a == &b)
                return 1.0;
            Real rho = 0.0;
            if (a.index)
                rho = a.name == b.name ? credit_index_series_correlation : credit_index_other_correlation;
            else
                rho = a.related && b.related ? credit_spread_related_name_correlation
                                             : credit_spread_other_name_correlation;
            return a.quality == b.quality ? rho : rho * credit_spread_quality_correlation;
        }

        /// The names of the CVA and of its hedges, the counterparty first.
        std::vector<CreditName> credit_names(const Sensitivities &s)
        {
            std::vector<CreditName> names(1);
            names[0].related = true;
            names[0].sector = s.sector;
            names[0].quality = s.quality;
            names[0].cva = s.credit_spread_delta;
            const auto add = [&names](const CreditName &entry)
            {
                const auto same = std::find_if(names.begin(), names.end(), [&entry](const CreditName &n)
                                               { return n.index == entry.index && n.name == entry.name &&
                                                        n.series == entry.series; });
                if (same == names.end())
                {
                    names.push_back(entry);
                    return;
                }
                if (same->sector != entry.sector || same->quality != entry.quality || same->related != entry.related)
                    throw InvalidInput("SA-CVA: the credit hedges on '" + entry.name +
                                       "' give it two sectors, credit qualities or relations to the counterparty");
                for (std::size_t k = 0; k < 5; ++k)
                    same->hedge[k] += entry.hedge[k];
            };
            for (const CreditSpreadHedge &h : s.credit_hedges)
            {
                const bool direct = h.name.empty();
                add({h.name, "", false, direct || h.legally_related, direct ? s.sector : h.sector, direct ? s.quality : h.quality, {}, h.delta});
            }
            for (const CreditIndexHedge &h : s.credit_index_hedges)
            {
                if (h.index.empty())
                    throw InvalidInput("SA-CVA: a credit index hedge names no index");
                add({h.index, h.series, true, false, ba_cva::Sector::Other, h.quality, {}, h.delta});
            }
            return names;
        }

        /// The counterparty credit spread class (MAR50.63 to 50.65).
        Real credit_spread_capital(const Sensitivities &s, Real multiplier)
        {
            std::map<int, std::vector<CreditName>> by_bucket;
            for (CreditName &n : credit_names(s))
            {
                const int b = n.bucket();
                by_bucket[b].push_back(std::move(n));
            }
            std::vector<Bucket> buckets;
            std::vector<int> numbers;
            for (const auto &[number, names] : by_bucket)
            {
                std::vector<std::array<Real, 5>> ws(names.size());
                Real sum = 0.0, sum_of_ws = 0.0, disallowed = 0.0;
                for (std::size_t n = 0; n < names.size(); ++n)
                {
                    const Real rw = names[n].risk_weight();
                    for (std::size_t k = 0; k < 5; ++k)
                    {
                        if (!std::isfinite(names[n].cva[k]) || !std::isfinite(names[n].hedge[k]))
                            throw InvalidInput("SA-CVA: a sensitivity is not finite");
                        ws[n][k] = rw * (names[n].cva[k] - names[n].hedge[k]);
                        sum_of_ws += ws[n][k];
                        disallowed += rw * names[n].hedge[k] * (rw * names[n].hedge[k]);
                    }
                }
                for (std::size_t n = 0; n < names.size(); ++n)
                    for (std::size_t m = 0; m < names.size(); ++m)
                    {
                        const Real rho = credit_correlation(names[n], names[m]);
                        for (std::size_t k = 0; k < 5; ++k)
                            for (std::size_t l = 0; l < 5; ++l)
                                sum += (k == l ? 1.0 : credit_spread_tenor_correlation) * rho * ws[n][k] * ws[m][l];
                    }
                buckets.push_back(
                    bucket(std::sqrt(std::max(sum, 0.0) + hedging_disallowance * disallowed), sum_of_ws));
                numbers.push_back(number);
            }
            return across_buckets(
                buckets, [&numbers](std::size_t i, std::size_t j)
                { return credit_spread_cross_bucket_correlation(numbers[i], numbers[j]); },
                multiplier);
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
            std::vector<InterestRateSensitivity> currencies{{"", s.interest_rate_delta, s.interest_rate_vega,
                                                             s.interest_rate_delta_hedge, s.interest_rate_vega_hedge}};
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
                    {
                        same->delta[k] += foreign.delta[k];
                        same->delta_hedge[k] += foreign.delta_hedge[k];
                    }
                    same->vega += foreign.vega;
                    same->vega_hedge += foreign.vega_hedge;
                }
            }
            std::vector<Bucket> delta, vega;
            for (const InterestRateSensitivity &c : currencies)
            {
                for (std::size_t k = 0; k < 5; ++k)
                {
                    finite(c.delta[k]);
                    finite(c.delta_hedge[k]);
                }
                if (c.currency.empty() || is_specified_currency(c.currency))
                    delta.push_back(five_tenor_bucket(c.delta, c.delta_hedge));
                else
                {
                    Real parallel = 0.0, hedge = 0.0;
                    for (std::size_t k = 0; k < 5; ++k)
                    {
                        parallel += c.delta[k];
                        hedge += c.delta_hedge[k];
                    }
                    delta.push_back(one_factor_bucket(parallel_shift_risk_weight, parallel, hedge));
                }
                vega.push_back(one_factor_bucket(interest_rate_vega_risk_weight, finite(c.vega), finite(c.vega_hedge)));
            }
            const auto gamma = [](std::size_t, std::size_t)
            { return interest_rate_cross_bucket_correlation; };
            out.interest_rate_delta = across_buckets(delta, gamma, multiplier);
            out.interest_rate_vega = across_buckets(vega, gamma, multiplier);
        }

        out.credit_spread_delta = credit_spread_capital(s, multiplier);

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
