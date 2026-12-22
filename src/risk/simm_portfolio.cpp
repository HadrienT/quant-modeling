#include "quantModeling/risk/simm_portfolio.hpp"

#include "quantModeling/risk/simm.hpp"
#include "quantModeling/utils/inverse_normal.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <string_view>
#include <tuple>

namespace quantModeling::simm
{
    namespace
    {
        // ── What a risk type reads of a row ─────────────────────────────

        enum class Kind
        {
            IrCurve,
            IrVol,
            Inflation,
            InflationVol,
            XccyBasis,
            CreditQ,
            CreditVolQ,
            BaseCorr,
            CreditNonQ,
            CreditVolNonQ,
            Equity,
            EquityVol,
            Commodity,
            CommodityVol,
            Fx,
            FxVol,
            Multiplier,
            AddOnFixed,
            AddOnFactor,
            Notional
        };

        enum class Qualifier
        {
            Currency,
            CurrencyPair,
            Name,
            ProductClass,
            None
        };

        enum class Bucket
        {
            None,
            CurrencyGroup, ///< empty, or the number of the table of §33
            Numbered       ///< 1..n, Residual when the class has one
        };

        enum class Label
        {
            None,
            Vertex,       ///< one of the 12 of §14
            CreditVertex, ///< one of the 5 of §15 and §16
            SubCurve,     ///< §14
            /// The payment currency of a credit sensitivity (§15); empty is
            /// "not stated", a risk factor apart.
            PaymentCurrency,
            /// The group of a non-qualifying tranche, CMBX say (§48). It
            /// decides between 85 % and 50 %, so it cannot be empty.
            GroupName
        };

        struct RiskType
        {
            const char *name;
            Kind kind;
            Qualifier qualifier;
            Bucket bucket;
            Label label1;
            Label label2;
        };

        constexpr RiskType risk_types[] = {
            {"Risk_IRCurve", Kind::IrCurve, Qualifier::Currency, Bucket::CurrencyGroup, Label::Vertex, Label::SubCurve},
            {"Risk_IRVol", Kind::IrVol, Qualifier::Currency, Bucket::CurrencyGroup, Label::Vertex, Label::None},
            {"Risk_Inflation", Kind::Inflation, Qualifier::Currency, Bucket::CurrencyGroup, Label::None, Label::None},
            {"Risk_InflationVol", Kind::InflationVol, Qualifier::Currency, Bucket::CurrencyGroup, Label::Vertex, Label::None},
            {"Risk_XCcyBasis", Kind::XccyBasis, Qualifier::Currency, Bucket::CurrencyGroup, Label::None, Label::None},
            {"Risk_CreditQ", Kind::CreditQ, Qualifier::Name, Bucket::Numbered, Label::CreditVertex, Label::PaymentCurrency},
            {"Risk_CreditVol", Kind::CreditVolQ, Qualifier::Name, Bucket::Numbered, Label::CreditVertex, Label::PaymentCurrency},
            {"Risk_BaseCorr", Kind::BaseCorr, Qualifier::Name, Bucket::None, Label::None, Label::None},
            {"Risk_CreditNonQ", Kind::CreditNonQ, Qualifier::Name, Bucket::Numbered, Label::CreditVertex, Label::GroupName},
            {"Risk_CreditVolNonQ", Kind::CreditVolNonQ, Qualifier::Name, Bucket::Numbered, Label::CreditVertex, Label::GroupName},
            {"Risk_Equity", Kind::Equity, Qualifier::Name, Bucket::Numbered, Label::None, Label::None},
            {"Risk_EquityVol", Kind::EquityVol, Qualifier::Name, Bucket::Numbered, Label::Vertex, Label::None},
            {"Risk_Commodity", Kind::Commodity, Qualifier::Name, Bucket::Numbered, Label::None, Label::None},
            {"Risk_CommodityVol", Kind::CommodityVol, Qualifier::Name, Bucket::Numbered, Label::Vertex, Label::None},
            {"Risk_FX", Kind::Fx, Qualifier::Currency, Bucket::None, Label::None, Label::None},
            {"Risk_FXVol", Kind::FxVol, Qualifier::CurrencyPair, Bucket::None, Label::Vertex, Label::None},
            {"Param_ProductClassMultiplier", Kind::Multiplier, Qualifier::ProductClass, Bucket::None, Label::None, Label::None},
            {"Param_AddOnFixedAmount", Kind::AddOnFixed, Qualifier::None, Bucket::None, Label::None, Label::None},
            {"Param_AddOnNotionalFactor", Kind::AddOnFactor, Qualifier::Name, Bucket::None, Label::None, Label::None},
            {"Notional", Kind::Notional, Qualifier::Name, Bucket::None, Label::None, Label::None},
        };

        constexpr std::array<const char *, vertices> vertex_names = {"2w", "1m", "3m", "6m", "1y", "2y",
                                                                     "3y", "5y", "10y", "15y", "20y", "30y"};
        /// §15: the credit spreads' vertices, as positions among the 12.
        constexpr std::array<std::size_t, 5> credit_vertices = {4, 5, 6, 7, 8};
        /// §14; the last two exist for USD only.
        constexpr std::array<const char *, 7> sub_curves = {"OIS", "Libor1m", "Libor3m", "Libor6m",
                                                            "Libor12m", "Prime", "Municipal"};
        constexpr std::size_t usd_only_sub_curve = 5;

        /// The active codes of ISO 4217, funds included, metals, baskets
        /// and test codes left out; and two that are not in it: CNH, the
        /// offshore renminbi, a currency apart here (WP 38, B2), and ZWL,
        /// withdrawn in 2024 and named by §67. A code that is not one would
        /// pass for a high-volatility currency (§33).
        constexpr std::string_view currencies =
            "AED AFN ALL AMD AOA ARS AUD AWG AZN BAM BBD BDT BHD BIF BMD BND BOB BOV BRL BSD "
            "BTN BWP BYN BZD CAD CDF CHE CHF CHW CLF CLP CNH CNY COP COU CRC CUP CVE CZK DJF "
            "DKK DOP DZD EGP ERN ETB EUR FJD FKP GBP GEL GHS GIP GMD GNF GTQ GYD HKD HNL HTG "
            "HUF IDR ILS INR IQD IRR ISK JMD JOD JPY KES KGS KHR KMF KPW KRW KWD KYD KZT LAK "
            "LBP LKR LRD LSL LYD MAD MDL MGA MKD MMK MNT MOP MRU MUR MVR MWK MXN MXV MYR MZN "
            "NAD NGN NIO NOK NPR NZD OMR PAB PEN PGK PHP PKR PLN PYG QAR RON RSD RUB RWF SAR "
            "SBD SCR SDG SEK SGD SHP SLE SOS SRD SSP STN SVC SYP SZL THB TJS TMT TND TOP TRY "
            "TTD TWD TZS UAH UGX USD USN UYI UYU UYW UZS VED VES VND VUV WST XAF XCD XCG XOF "
            "XPF YER ZAR ZMW ZWG ZWL";

        bool is_currency(const std::string &s)
        {
            return s.size() == 3 && s.find(' ') == std::string::npos &&
                   currencies.find(s) != std::string_view::npos;
        }

        // ── Aggregation ─────────────────────────────────────────────────

        /// One weighted risk factor of a bucket.
        struct Exposure
        {
            std::string group; ///< same_name_correlation applies within it
            Real weighted;     ///< WS_k, VR_k or CVR_k
            Real concentration = 1.0;
        };

        Real ratio(Real a, Real b)
        {
            return std::min(a, b) / std::max(a, b);
        }

        Real concentration_factor(Real net, Real threshold)
        {
            return std::max(1.0, std::sqrt(std::fabs(net) / threshold));
        }

        Real root(Real x)
        {
            return std::sqrt(std::max(x, 0.0)); // rounding can leave -1e-20
        }

        /// K and S of a bucket (§7c and §7d, §8c and §8d, §10e and §10f,
        /// §11c and §11d), with its concentration factor for the g of the
        /// interest rate class.
        struct BucketMargin
        {
            Real K = 0.0;
            Real S = 0.0;
            Real concentration = 1.0;
        };

        Real clamp_to(Real sum, Real K)
        {
            return std::max(std::min(sum, K), -K);
        }

        /// K and S of exposures whose correlation is rho(k, l) for k != l.
        template <class Correlation>
        BucketMargin within(const std::vector<Real> &v, const Correlation &rho)
        {
            Real squares = 0.0, sum = 0.0;
            for (std::size_t k = 0; k < v.size(); ++k)
            {
                sum += v[k];
                squares += v[k] * v[k];
                for (std::size_t l = 0; l < k; ++l)
                    squares += 2.0 * rho(k, l) * v[k] * v[l];
            }
            BucketMargin out;
            out.K = root(squares);
            out.S = clamp_to(sum, out.K);
            return out;
        }

        /// sqrt(Σ K_b² + Σ Σ γ_bc S_b S_c), gamma(b, c) for b != c.
        template <class Correlation>
        Real across(const std::vector<BucketMargin> &buckets, const Correlation &gamma)
        {
            Real squares = 0.0;
            for (std::size_t b = 0; b < buckets.size(); ++b)
            {
                squares += buckets[b].K * buckets[b].K;
                for (std::size_t c = 0; c < b; ++c)
                    squares += 2.0 * gamma(b, c) * buckets[b].S * buckets[c].S;
            }
            return root(squares);
        }

        /// §11d: max(Σ CVR + λ sqrt(...), 0), given what is under the root.
        Real curvature_charge(Real total, Real absolute, Real aggregated)
        {
            if (absolute == 0.0)
                return 0.0;
            static const Real q = inverse_normal_cdf(0.995);
            const Real theta = std::min(total / absolute, 0.0);
            const Real lambda = (q * q - 1.0) * (1.0 + theta) - theta;
            return std::max(total + lambda * aggregated, 0.0);
        }

        /// The buckets of a class by index: 0 is bucket 1, `buckets` the
        /// residual one.
        using BucketedExposures = std::map<std::size_t, std::vector<Exposure>>;

        std::vector<Real> values_of(const std::vector<Exposure> &exposures)
        {
            std::vector<Real> v;
            v.reserve(exposures.size());
            for (const Exposure &e : exposures)
                v.push_back(e.weighted);
            return v;
        }

        /// §8c, §8d and §10e, §10f for the bucketed classes.
        Real bucketed_margin(const BucketedParameters &p, const BucketedExposures &buckets)
        {
            std::vector<BucketMargin> regular;
            std::vector<std::size_t> index;
            Real residual = 0.0;
            for (const auto &[b, exposures] : buckets)
            {
                const BucketMargin m = within(
                    values_of(exposures),
                    [&](std::size_t k, std::size_t l)
                    {
                        const Real rho = exposures[k].group == exposures[l].group ? p.same_name_correlation[b]
                                                                                  : p.other_name_correlation[b];
                        return rho * ratio(exposures[k].concentration, exposures[l].concentration);
                    });
                if (b == p.buckets)
                    residual = m.K;
                else
                {
                    regular.push_back(m);
                    index.push_back(b);
                }
            }
            return across(regular, [&](std::size_t b, std::size_t c)
                          { return p.bucket_correlation[index[b]][index[c]]; }) +
                   residual;
        }

        /// §11c and §11d for the bucketed classes: squared correlations, no
        /// concentration, the residual bucket on its own.
        Real bucketed_curvature(const BucketedParameters &p, const BucketedExposures &buckets)
        {
            std::vector<BucketMargin> regular;
            std::vector<std::size_t> index;
            Real total = 0.0, absolute = 0.0, residual = 0.0;
            for (const auto &[b, exposures] : buckets)
            {
                const BucketMargin m = within(
                    values_of(exposures),
                    [&](std::size_t k, std::size_t l)
                    {
                        const Real rho = exposures[k].group == exposures[l].group ? p.same_name_correlation[b]
                                                                                  : p.other_name_correlation[b];
                        return rho * rho;
                    });
                Real sum = 0.0, magnitude = 0.0;
                for (const Exposure &e : exposures)
                {
                    sum += e.weighted;
                    magnitude += std::fabs(e.weighted);
                }
                if (b == p.buckets)
                    residual = curvature_charge(sum, magnitude, m.K);
                else
                {
                    total += sum;
                    absolute += magnitude;
                    regular.push_back(m);
                    index.push_back(b);
                }
            }
            const Real aggregated = across(regular, [&](std::size_t b, std::size_t c)
                                           {
                                               const Real gamma = p.bucket_correlation[index[b]][index[c]];
                                               return gamma * gamma; });
            return curvature_charge(total, absolute, aggregated) + residual;
        }

        // ── Net sensitivities of one product class ──────────────────────

        /// One currency of the interest rate class.
        struct RatesBucket
        {
            /// By sub-curve, for those the portfolio has.
            std::map<std::size_t, std::array<Real, vertices>> delta;
            Real inflation = 0.0;
            Real cross_currency_basis = 0.0;
            /// Σ σ ∂V/∂σ by expiry. Inflation has one risk factor per
            /// currency (§14, §10c): its expiries only matter to the scaling
            /// function of the curvature.
            std::array<Real, vertices> vega{};
            std::array<Real, vertices> inflation_vega{};
        };

        /// Issuer or tranche, group, payment currency, vertex; for equity and
        /// commodity, the name alone.
        using FactorKey = std::tuple<std::string, std::string, std::string, std::size_t>;

        struct BucketedBook
        {
            /// By bucket.
            std::map<std::size_t, std::map<FactorKey, Real>> delta;
            /// By bucket; equity and commodity: ∂V/∂σ of each expiry.
            std::map<std::size_t, std::map<FactorKey, Real>> vega;
        };

        struct FxBook
        {
            std::map<std::string, Real> delta;
            std::map<std::pair<std::string, std::string>, std::array<Real, vertices>> vega;
        };

        struct Book
        {
            std::map<std::string, RatesBucket> rates;
            BucketedBook credit_qualifying;
            BucketedBook credit_non_qualifying;
            BucketedBook equity;
            BucketedBook commodity;
            std::map<std::string, Real> base_correlation;
            FxBook fx;
        };

        // ── The risk classes ────────────────────────────────────────────

        /// Interest rates (§7, §10, §11). `p` is null under a version that
        /// has one currency and one sub-curve only: the reader made sure
        /// that nothing here needs more.
        RiskClassMargin rates_margin(const RatesParameters &r, const RatesPortfolioParameters *p,
                                     const std::map<std::string, RatesBucket> &book)
        {
            std::vector<BucketMargin> delta, vega, curvature;
            Real total = 0.0, absolute = 0.0;
            for (const auto &[currency, bucket] : book)
            {
                const CurrencyParameters &c = r.groups[static_cast<std::size_t>(r.group_of(currency))];

                // Delta. The concentration counts inflation, not the basis
                // (§7b); every one of them is in K and S (§7c, §7d).
                Real net = bucket.inflation;
                for (const auto &[curve, s] : bucket.delta)
                    for (const Real x : s)
                        net += x;
                const Real cr = concentration_factor(net, c.delta_concentration_threshold);
                struct Factor
                {
                    std::size_t curve;
                    std::size_t vertex;
                };
                std::vector<Factor> factors;
                std::vector<Real> ws;
                for (const auto &[curve, s] : bucket.delta)
                    for (std::size_t k = 0; k < vertices; ++k)
                    {
                        factors.push_back({curve, k});
                        ws.push_back(c.risk_weight[k] * s[k] * cr);
                    }
                const std::size_t yields = ws.size();
                if (p != nullptr)
                {
                    ws.push_back(p->inflation_risk_weight * bucket.inflation * cr);
                    ws.push_back(p->cross_currency_basis_risk_weight * bucket.cross_currency_basis);
                }
                BucketMargin m = within(ws, [&](std::size_t k, std::size_t l) // l < k
                                        {
                                            if (k == yields + 1)
                                                return p->cross_currency_basis_correlation;
                                            if (k == yields)
                                                return p->inflation_correlation;
                                            const Real rho = r.correlation[factors[k].vertex][factors[l].vertex];
                                            return factors[k].curve == factors[l].curve ? rho : p->sub_curve_correlation * rho; });
                m.concentration = cr;
                delta.push_back(m);

                // Vega: the inner factors f are 1 (§10e).
                std::vector<Real> vr(bucket.vega.begin(), bucket.vega.end());
                std::vector<Real> cvr;
                for (std::size_t k = 0; k < vertices; ++k)
                    cvr.push_back(scaling_function(r.vertex_years[k]) * bucket.vega[k]);
                if (p != nullptr)
                {
                    Real v = 0.0, w = 0.0;
                    for (std::size_t k = 0; k < vertices; ++k)
                    {
                        v += bucket.inflation_vega[k];
                        w += scaling_function(r.vertex_years[k]) * bucket.inflation_vega[k];
                    }
                    vr.push_back(v);
                    cvr.push_back(w);
                }
                Real exposure = 0.0;
                for (const Real v : vr)
                    exposure += v;
                const Real vcr = concentration_factor(exposure, c.vega_concentration_threshold);
                for (Real &v : vr)
                    v *= r.vega_risk_weight * vcr;
                const auto rho = [&](std::size_t k, std::size_t l) // l < k
                { return k == vertices ? p->inflation_correlation : r.correlation[k][l]; };
                m = within(vr, rho);
                m.concentration = vcr;
                vega.push_back(m);

                curvature.push_back(within(cvr, [&](std::size_t k, std::size_t l)
                                           { return rho(k, l) * rho(k, l); }));
                for (const Real x : cvr)
                {
                    total += x;
                    absolute += std::fabs(x);
                }
            }
            const Real gamma = p != nullptr ? p->currency_correlation : 0.0;
            RiskClassMargin out;
            out.delta = across(delta, [&](std::size_t b, std::size_t c)
                               { return gamma * ratio(delta[b].concentration, delta[c].concentration); });
            out.vega = across(vega, [&](std::size_t b, std::size_t c)
                              { return gamma * ratio(vega[b].concentration, vega[c].concentration); });
            const Real aggregated = across(curvature, [&](std::size_t, std::size_t)
                                           { return gamma * gamma; });
            out.curvature = curvature_charge(total, absolute, aggregated) /
                            (r.historical_volatility_ratio * r.historical_volatility_ratio);
            return out;
        }

        /// Credit: the concentration of an issuer (or a tranche) sums its
        /// vertices and payment currencies (§8b, §10d).
        BucketedExposures credit_exposures(const std::map<std::size_t, std::map<FactorKey, Real>> &net,
                                           const std::vector<Real> &risk_weight, const std::vector<Real> &threshold)
        {
            BucketedExposures out;
            for (const auto &[b, factors] : net)
            {
                std::map<std::string, Real> by_name;
                for (const auto &[key, s] : factors)
                    by_name[std::get<0>(key)] += s;
                for (const auto &[key, s] : factors)
                {
                    const Real cr = concentration_factor(by_name[std::get<0>(key)], threshold[b]);
                    out[b].push_back({std::get<1>(key), risk_weight[b] * s * cr, cr});
                }
            }
            return out;
        }

        RiskClassMargin credit_margin(const RatesParameters &r, const BucketedParameters &p, const BucketedBook &book)
        {
            RiskClassMargin out;
            out.delta = bucketed_margin(p, credit_exposures(book.delta, p.risk_weight, p.delta_concentration_threshold));
            out.vega = bucketed_margin(p, credit_exposures(book.vega, p.vega_risk_weight, p.vega_concentration_threshold));
            // A risk factor is an expiry of an issuer: each has its own
            // scaling, and they meet through ρ² only (§10a, §11a).
            BucketedExposures cvr;
            for (const auto &[b, factors] : book.vega)
                for (const auto &[key, s] : factors)
                    cvr[b].push_back({std::get<1>(key), scaling_function(r.vertex_years[std::get<3>(key)]) * s});
            out.curvature = bucketed_curvature(p, cvr);
            return out;
        }

        /// σ of §10b, in points of lognormal volatility.
        Real implied_volatility(Real risk_weight)
        {
            static const Real scale = std::sqrt(365.0 / 14.0) / inverse_normal_cdf(0.99);
            return risk_weight * scale;
        }

        /// Equity and commodity: one risk factor per name.
        /// @param no_curvature a bucket whose curvature is zero (§11b);
        ///        `buckets + 1`, which does not exist, for none.
        RiskClassMargin price_margin(const RatesParameters &r, const BucketedParameters &p, const BucketedBook &book,
                                     std::size_t no_curvature)
        {
            BucketedExposures ws, vr, cvr;
            for (const auto &[b, factors] : book.delta)
                for (const auto &[key, s] : factors)
                {
                    const Real cr = concentration_factor(s, p.delta_concentration_threshold[b]);
                    ws[b].push_back({std::get<0>(key), p.risk_weight[b] * s * cr, cr});
                }
            for (const auto &[b, factors] : book.vega)
            {
                const Real sigma = implied_volatility(p.risk_weight[b]);
                std::map<std::string, std::pair<Real, Real>> by_name; // Σ_j, and Σ_j scaled
                for (const auto &[key, s] : factors)
                {
                    auto &[plain, scaled] = by_name[std::get<0>(key)];
                    plain += sigma * s;
                    scaled += scaling_function(r.vertex_years[std::get<3>(key)]) * sigma * s;
                }
                for (const auto &[name, sums] : by_name)
                {
                    const Real exposure = p.historical_volatility_ratio * sums.first; // §10c
                    const Real vcr = concentration_factor(exposure, p.vega_concentration_threshold[b]);
                    vr[b].push_back({name, p.vega_risk_weight[b] * exposure * vcr, vcr});
                    if (b != no_curvature)
                        cvr[b].push_back({name, sums.second}); // no HVR: §11a
                }
            }
            RiskClassMargin out;
            out.delta = bucketed_margin(p, ws);
            out.vega = bucketed_margin(p, vr);
            out.curvature = bucketed_curvature(p, cvr);
            return out;
        }

        /// FX: a single bucket (§66).
        RiskClassMargin fx_margin(const RatesParameters &r, const FxParameters &p, const FxBook &book,
                                  const std::string &calculation_currency)
        {
            const std::size_t home = p.volatility_group(calculation_currency);
            RiskClassMargin out;

            std::vector<Real> ws, cr;
            std::vector<std::size_t> group;
            for (const auto &[currency, s] : book.delta)
            {
                if (currency == calculation_currency)
                    continue; // not a risk factor (§19, §28, §69)
                group.push_back(p.volatility_group(currency));
                cr.push_back(concentration_factor(s, p.delta_concentration_threshold[p.category(currency)]));
                ws.push_back(p.risk_weight[group.back()][home] * s * cr.back());
            }
            out.delta = within(ws, [&](std::size_t k, std::size_t l)
                               { return p.correlation[home][group[k]][group[l]] * ratio(cr[k], cr[l]); })
                            .K;

            std::vector<Real> vr, vcr, cvr;
            Real total = 0.0, absolute = 0.0;
            for (const auto &[pair, expiries] : book.vega)
            {
                const Real sigma = implied_volatility(
                    p.risk_weight[p.volatility_group(pair.first)][p.volatility_group(pair.second)]);
                Real plain = 0.0, scaled = 0.0;
                for (std::size_t j = 0; j < vertices; ++j)
                {
                    plain += sigma * expiries[j];
                    scaled += scaling_function(r.vertex_years[j]) * sigma * expiries[j];
                }
                const Real exposure = p.historical_volatility_ratio * plain;
                vcr.push_back(concentration_factor(
                    exposure, p.vega_concentration_threshold[p.category(pair.first)][p.category(pair.second)]));
                vr.push_back(p.vega_risk_weight * exposure * vcr.back());
                cvr.push_back(scaled);
                total += scaled;
                absolute += std::fabs(scaled);
            }
            const Real rho = p.vega_correlation;
            out.vega = within(vr, [&](std::size_t k, std::size_t l)
                              { return rho * ratio(vcr[k], vcr[l]); })
                           .K;
            out.curvature = curvature_charge(total, absolute, within(cvr, [&](std::size_t, std::size_t)
                                                                     { return rho * rho; })
                                                                  .K);
            return out;
        }

        /// §13.
        Real base_correlation_margin(const PortfolioParameters &p, const std::map<std::string, Real> &book)
        {
            std::vector<Real> ws;
            for (const auto &[family, s] : book)
                ws.push_back(p.base_correlation_risk_weight * s);
            return within(ws, [&](std::size_t, std::size_t)
                          { return p.base_correlation_correlation; })
                .K;
        }

        // ── Reading the rows ────────────────────────────────────────────

        /// The rows of a portfolio, checked and netted.
        struct Reader
        {
            const ParameterSet &set;
            /// 1 on the collect side, -1 on the post side.
            Real sign;
            std::array<Book, product_classes> books;
            std::array<std::optional<Real>, product_classes> multipliers;
            Real fixed_add_on = 0.0;
            std::map<std::string, Real> add_on_factors;
            std::map<std::string, Real> notionals;
            /// What a row said of a name (its bucket, its group), by risk
            /// class and name: another row cannot say otherwise.
            std::map<std::pair<std::string, std::string>, std::string> buckets, groups;

            std::size_t row = 0;

            [[noreturn]] void refuse(const std::string &why) const
            {
                throw InvalidInput("SIMM, row " + std::to_string(row) + ": " + why);
            }

            std::size_t product_class(const std::string &name) const
            {
                for (std::size_t i = 0; i < product_classes; ++i)
                    if (name == name_of(static_cast<ProductClass>(i)))
                        return i;
                refuse("unknown product class '" + name + "' (RatesFX, Credit, Equity, Commodity)");
            }

            std::size_t vertex(const CrifRecord &r, Label kind) const
            {
                for (std::size_t k = 0; k < vertices; ++k)
                    if (r.label1 == vertex_names[k])
                    {
                        if (kind == Label::CreditVertex &&
                            std::find(credit_vertices.begin(), credit_vertices.end(), k) == credit_vertices.end())
                            break;
                        return k;
                    }
                refuse(r.risk_type + ": unknown tenor '" + r.label1 + "' (" +
                       (kind == Label::CreditVertex ? "1y, 2y, 3y, 5y, 10y"
                                                    : "2w, 1m, 3m, 6m, 1y, 2y, 3y, 5y, 10y, 15y, 20y, 30y") +
                       ")");
            }

            /// 0-based; the number of buckets for the residual one.
            std::size_t numbered_bucket(const CrifRecord &r, const BucketedParameters &p) const
            {
                if (p.buckets == 0)
                    refuse(r.risk_type + ": version " + set.version + " as given has no parameters for this risk class");
                if (p.residual && r.bucket == "Residual")
                    return p.buckets;
                for (std::size_t b = 0; b < p.buckets; ++b)
                    if (r.bucket == std::to_string(b + 1))
                        return b;
                refuse(r.risk_type + ": unknown bucket '" + r.bucket + "' (1 to " + std::to_string(p.buckets) +
                       (p.residual ? ", Residual)" : ")"));
            }

            /// The amount in USD, the unit of the thresholds.
            Real usd(const CrifRecord &r) const
            {
                if (r.amount_usd)
                    return *r.amount_usd;
                if (r.amount_currency != "USD")
                    refuse(r.risk_type + ": an amount in '" + r.amount_currency +
                           "' needs its value in USD, the currency of the concentration thresholds");
                return r.amount;
            }

            /// The two amounts of a row are one amount.
            void check_amounts(const CrifRecord &r, const RiskType &t) const
            {
                if (!std::isfinite(r.amount))
                    refuse(r.risk_type + ": the amount is not finite");
                if (!r.amount_currency.empty() && !is_currency(r.amount_currency))
                    refuse(r.risk_type + ": unknown currency of the amount '" + r.amount_currency + "'");
                if (!r.amount_usd)
                    return;
                const Real usd = *r.amount_usd;
                if (!std::isfinite(usd))
                    refuse(r.risk_type + ": the amount in USD is not finite");
                if (r.amount == usd)
                    return;
                const bool a_pure_number = t.kind == Kind::Multiplier || t.kind == Kind::AddOnFactor;
                if (a_pure_number || r.amount_currency.empty() || r.amount_currency == "USD")
                    refuse(r.risk_type + ": Amount " + std::to_string(r.amount) + " and AmountUSD " +
                           std::to_string(usd) + " should be the same");
                if (r.amount * usd < 0.0 || r.amount == 0.0)
                    refuse(r.risk_type + ": Amount " + std::to_string(r.amount) + " " + r.amount_currency +
                           " and AmountUSD " + std::to_string(usd) + " have opposite signs");
            }

            /// One name has one bucket (§38, §45, §56, §61) and one group
            /// (§48), whatever the row: two would not net, and each would be
            /// measured against a threshold of its own.
            void check_same(std::map<std::pair<std::string, std::string>, std::string> &said, const CrifRecord &r,
                            const char *what, const std::string &value)
            {
                std::string risk_class = r.risk_type;
                if (const auto vol = risk_class.find("Vol"); vol != std::string::npos)
                    risk_class.erase(vol, 3);
                if (risk_class == "Risk_Credit") // the vega of Risk_CreditQ is Risk_CreditVol
                    risk_class += "Q";
                const auto [known, first] = said.try_emplace({risk_class, r.qualifier}, value);
                if (!first && known->second != value)
                    refuse(r.risk_type + ": '" + r.qualifier + "' is in " + what + " '" + value +
                           "' here and '" + known->second + "' on an earlier row");
            }

            const RiskType &type_of(const CrifRecord &r) const
            {
                for (const RiskType &t : risk_types)
                    if (r.risk_type == t.name)
                        return t;
                refuse("unknown risk type '" + r.risk_type + "'");
            }

            /// Everything a row must satisfy whatever its risk class.
            void check(const CrifRecord &r, const RiskType &t)
            {
                check_amounts(r, t);
                switch (t.qualifier)
                {
                    case Qualifier::Currency:
                        if (!is_currency(r.qualifier))
                            refuse(r.risk_type + ": the qualifier must be an ISO currency, not '" + r.qualifier + "'");
                        break;
                    case Qualifier::CurrencyPair:
                        if (r.qualifier.size() != 6 || !is_currency(r.qualifier.substr(0, 3)) ||
                            !is_currency(r.qualifier.substr(3)) || r.qualifier.substr(0, 3) == r.qualifier.substr(3))
                            refuse(r.risk_type + ": the qualifier must be a pair of currencies such as USDJPY, not '" +
                                   r.qualifier + "'");
                        break;
                    case Qualifier::Name:
                        if (r.qualifier.empty())
                            refuse(r.risk_type + ": the qualifier is empty");
                        break;
                    case Qualifier::ProductClass:
                        product_class(r.qualifier);
                        break;
                    case Qualifier::None:
                        if (!r.qualifier.empty())
                            refuse(r.risk_type + " has no qualifier, not '" + r.qualifier + "'");
                        break;
                }
                if (t.bucket == Bucket::None && !r.bucket.empty())
                    refuse(r.risk_type + " has no bucket, not '" + r.bucket + "'");
                if (t.bucket == Bucket::CurrencyGroup && !r.bucket.empty())
                {
                    const CurrencyGroup g = set.rates.group_of(r.qualifier);
                    const std::string table = g == CurrencyGroup::HighVolatility  ? "3"
                                              : g == CurrencyGroup::LowVolatility ? "2"
                                                                                  : "1";
                    if (r.bucket != table)
                        refuse(r.risk_type + ": bucket '" + r.bucket + "' is not that of " + r.qualifier +
                               ", in table " + table + " of the risk weights");
                }
                if (t.label1 == Label::None && !r.label1.empty())
                    refuse(r.risk_type + " has no Label1, not '" + r.label1 + "'");
                if (t.label2 == Label::None && !r.label2.empty())
                    refuse(r.risk_type + " has no Label2, not '" + r.label2 + "'");
                if (t.label2 == Label::PaymentCurrency && !r.label2.empty() && !is_currency(r.label2))
                    refuse(r.risk_type + ": Label2 is the payment currency, not '" + r.label2 + "'");
                if (t.label2 == Label::GroupName && r.label2.empty())
                    refuse(r.risk_type + ": Label2 is empty; it is the group name of the tranche (CMBX, ABX, ...), "
                                         "on which the correlation of §48 depends");
                if (t.bucket == Bucket::Numbered)
                    check_same(buckets, r, "bucket", r.bucket);
                if (t.label2 == Label::GroupName)
                    check_same(groups, r, "group", r.label2);
            }

            void read(const CrifRecord &r)
            {
                const RiskType &t = type_of(r);
                check(r, t);
                const bool parameter = t.kind == Kind::Multiplier || t.kind == Kind::AddOnFixed ||
                                       t.kind == Kind::AddOnFactor || t.kind == Kind::Notional;
                if (parameter && !r.product_class.empty())
                    refuse(r.risk_type + " has no product class, not '" + r.product_class + "'");

                switch (t.kind)
                {
                    case Kind::Multiplier:
                    {
                        std::optional<Real> &m = multipliers[product_class(r.qualifier)];
                        if (m)
                            refuse("a second multiplier for " + r.qualifier);
                        if (r.amount < 1.0)
                            refuse("the multiplier of " + r.qualifier + " is below 1, its minimum (section L)");
                        m = r.amount;
                        return;
                    }
                    case Kind::AddOnFixed:
                        if (usd(r) < 0.0)
                            refuse("a negative fixed add-on");
                        fixed_add_on += usd(r);
                        return;
                    case Kind::AddOnFactor:
                        if (r.amount < 0.0)
                            refuse("a negative add-on factor for " + r.qualifier);
                        if (!add_on_factors.emplace(r.qualifier, r.amount).second)
                            refuse("a second add-on factor for " + r.qualifier);
                        return;
                    case Kind::Notional:
                        notionals[r.qualifier] += std::fabs(usd(r)); // section L: absolute trade notionals
                        return;
                    default:
                        break;
                }

                Book &book = books[product_class(r.product_class)];
                const Real s = sign * usd(r);
                if (!set.portfolio && t.kind != Kind::IrCurve && t.kind != Kind::IrVol)
                    refuse(r.risk_type + " is not covered by the parameters of version " + set.version +
                           ", transcribed for the interest rates of one currency");
                switch (t.kind)
                {
                    case Kind::IrCurve:
                    {
                        std::size_t curve = 0;
                        while (curve < sub_curves.size() && r.label2 != sub_curves[curve])
                            ++curve;
                        if (curve == sub_curves.size())
                            refuse("Risk_IRCurve: unknown sub-curve '" + r.label2 +
                                   "' (OIS, Libor1m, Libor3m, Libor6m, Libor12m, Prime, Municipal)");
                        if (curve >= usd_only_sub_curve && r.qualifier != "USD")
                            refuse("Risk_IRCurve: the sub-curve " + r.label2 + " exists for USD only, not " + r.qualifier);
                        const std::size_t k = vertex(r, t.label1);
                        // An array of zeros the first time.
                        book.rates[r.qualifier].delta[curve][k] += s;
                        break;
                    }
                    case Kind::IrVol:
                        book.rates[r.qualifier].vega[vertex(r, t.label1)] += s;
                        break;
                    case Kind::Inflation:
                        book.rates[r.qualifier].inflation += s;
                        break;
                    case Kind::InflationVol:
                        book.rates[r.qualifier].inflation_vega[vertex(r, t.label1)] += s;
                        break;
                    case Kind::XccyBasis:
                        book.rates[r.qualifier].cross_currency_basis += s;
                        break;
                    case Kind::CreditQ:
                    case Kind::CreditVolQ:
                    {
                        const std::size_t b = numbered_bucket(r, set.portfolio->credit_qualifying);
                        auto &net = t.kind == Kind::CreditQ ? book.credit_qualifying.delta : book.credit_qualifying.vega;
                        net[b][{r.qualifier, r.qualifier, r.label2, vertex(r, t.label1)}] += s;
                        break;
                    }
                    case Kind::BaseCorr:
                        if (set.portfolio->credit_qualifying.buckets == 0)
                            refuse(r.risk_type + ": version " + set.version +
                                   " as given has no parameters for this risk class");
                        book.base_correlation[r.qualifier] += s;
                        break;
                    case Kind::CreditNonQ:
                    case Kind::CreditVolNonQ:
                    {
                        const std::size_t b = numbered_bucket(r, set.portfolio->credit_non_qualifying);
                        auto &net = t.kind == Kind::CreditNonQ ? book.credit_non_qualifying.delta
                                                               : book.credit_non_qualifying.vega;
                        net[b][{r.qualifier, r.label2, "", vertex(r, t.label1)}] += s;
                        break;
                    }
                    case Kind::Equity:
                        book.equity.delta[numbered_bucket(r, set.portfolio->equity)][{r.qualifier, "", "", 0}] += s;
                        break;
                    case Kind::EquityVol:
                        book.equity.vega[numbered_bucket(r, set.portfolio->equity)]
                                        [{r.qualifier, "", "", vertex(r, t.label1)}] += s;
                        break;
                    case Kind::Commodity:
                        book.commodity.delta[numbered_bucket(r, set.portfolio->commodity)][{r.qualifier, "", "", 0}] += s;
                        break;
                    case Kind::CommodityVol:
                        book.commodity.vega[numbered_bucket(r, set.portfolio->commodity)]
                                           [{r.qualifier, "", "", vertex(r, t.label1)}] += s;
                        break;
                    case Kind::Fx:
                        book.fx.delta[r.qualifier] += s;
                        break;
                    case Kind::FxVol:
                    {
                        // USDJPY and JPYUSD are one pair (§19); the tables of
                        // §69 and §86 are symmetric.
                        const std::string a = r.qualifier.substr(0, 3), b = r.qualifier.substr(3);
                        book.fx.vega[{std::min(a, b), std::max(a, b)}][vertex(r, t.label1)] += s;
                        break;
                    }
                    default:
                        break; // the parameters, read above
                }
            }
        };

        /// §88's order is that of RiskClass.
        Real product_class_simm(const std::optional<PortfolioParameters> &p,
                                const std::array<RiskClassMargin, risk_classes> &risk)
        {
            Real squares = 0.0;
            for (std::size_t r = 0; r < risk_classes; ++r)
                for (std::size_t s = 0; s < risk_classes; ++s)
                {
                    // Without the other classes, theirs are zero.
                    const Real psi = r == s ? 1.0 : p ? p->risk_class_correlation[r][s]
                                                      : 0.0;
                    squares += psi * risk[r].total() * risk[s].total();
                }
            return root(squares);
        }
    } // namespace

    const char *name_of(Side s)
    {
        switch (s)
        {
            case Side::Collect:
                return "collect";
            case Side::Post:
                return "post";
        }
        throw InvalidInput("SIMM: unknown side");
    }

    Side side_named(const std::string &name)
    {
        for (const Side s : {Side::Collect, Side::Post})
            if (name == name_of(s))
                return s;
        throw InvalidInput("SIMM: the side is 'collect' or 'post', not '" + name + "'");
    }

    const char *name_of(RiskClass r)
    {
        switch (r)
        {
            case RiskClass::InterestRate:
                return "Rates";
            case RiskClass::CreditQualifying:
                return "CreditQ";
            case RiskClass::CreditNonQualifying:
                return "CreditNonQ";
            case RiskClass::Equity:
                return "Equity";
            case RiskClass::Commodity:
                return "Commodity";
            case RiskClass::Fx:
                return "FX";
        }
        throw InvalidInput("SIMM: unknown risk class");
    }

    const char *name_of(ProductClass p)
    {
        switch (p)
        {
            case ProductClass::RatesFx:
                return "RatesFX";
            case ProductClass::Credit:
                return "Credit";
            case ProductClass::Equity:
                return "Equity";
            case ProductClass::Commodity:
                return "Commodity";
        }
        throw InvalidInput("SIMM: unknown product class");
    }

    PortfolioMargin portfolio_margin(const std::vector<CrifRecord> &records,
                                     const std::string &calculation_currency, const std::string &version,
                                     Side side)
    {
        return portfolio_margin(records, calculation_currency, parameter_set(version), side);
    }

    PortfolioMargin portfolio_margin(const std::vector<CrifRecord> &records,
                                     const std::string &calculation_currency, const ParameterSet &set,
                                     Side side)
    {
        if (!is_currency(calculation_currency))
            throw InvalidInput("SIMM: the calculation currency must be an ISO code, not '" + calculation_currency +
                               "'");
        Reader reader{set, side == Side::Post ? -1.0 : 1.0, {}, {}, 0.0, {}, {}, {}, {}, 0};
        for (const CrifRecord &r : records)
        {
            ++reader.row;
            reader.read(r);
        }

        PortfolioMargin out;
        out.version = set.version;
        out.side = side;
        out.calculation_currency = calculation_currency;
        for (std::size_t i = 0; i < product_classes; ++i)
        {
            const Book &book = reader.books[i];
            ProductClassMargin &product = out.product[i];
            const auto at = [&product](RiskClass r) -> RiskClassMargin &
            { return product.risk[static_cast<std::size_t>(r)]; };

            if (!set.portfolio && (book.rates.size() > 1 ||
                                   (book.rates.size() == 1 && book.rates.begin()->second.delta.size() > 1)))
                throw InvalidInput("SIMM: the parameters of version " + set.version +
                                   " are transcribed for the rates of one currency and one sub-curve");
            at(RiskClass::InterestRate) =
                rates_margin(set.rates, set.portfolio ? &set.portfolio->rates : nullptr, book.rates);
            if (set.portfolio)
            {
                const PortfolioParameters &p = *set.portfolio;
                at(RiskClass::CreditQualifying) = credit_margin(set.rates, p.credit_qualifying, book.credit_qualifying);
                at(RiskClass::CreditQualifying).base_correlation = base_correlation_margin(p, book.base_correlation);
                at(RiskClass::CreditNonQualifying) =
                    credit_margin(set.rates, p.credit_non_qualifying, book.credit_non_qualifying);
                // §11b: bucket 12, the volatility indexes, has no curvature.
                constexpr std::size_t volatility_indexes = 11;
                at(RiskClass::Equity) = price_margin(set.rates, p.equity, book.equity, volatility_indexes);
                at(RiskClass::Commodity) =
                    price_margin(set.rates, p.commodity, book.commodity, p.commodity.buckets + 1);
                at(RiskClass::Fx) = fx_margin(set.rates, p.fx, book.fx, calculation_currency);
            }
            product.simm = product_class_simm(set.portfolio, product.risk);
            product.multiplier = reader.multipliers[i].value_or(1.0);
            out.simm += product.simm;
            out.additional += (product.multiplier - 1.0) * product.simm;
        }

        // Section L.
        out.add_on = reader.fixed_add_on;
        for (const auto &[product, notional] : reader.notionals)
            if (!reader.add_on_factors.contains(product))
                throw InvalidInput("SIMM: a notional for '" + product + "', and no Param_AddOnNotionalFactor row for it");
        for (const auto &[product, percent] : reader.add_on_factors)
        {
            const auto notional = reader.notionals.find(product);
            if (notional == reader.notionals.end())
                throw InvalidInput("SIMM: an add-on factor for '" + product + "', and no Notional row for it");
            out.add_on += percent / 100.0 * notional->second;
        }
        out.additional += out.add_on;
        return out;
    }

} // namespace quantModeling::simm
