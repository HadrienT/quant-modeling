#include "quantModeling/risk/regulatory/frtb_sbm.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <map>
#include <string_view>
#include <tuple>

namespace quantModeling::frtb
{
    namespace
    {
        [[noreturn]] void refuse(const std::string &what)
        {
            throw InvalidInput("FRTB: " + what);
        }

        Real finite(Real x)
        {
            if (!std::isfinite(x))
                refuse("an amount is not finite");
            return x;
        }

        /// Finite amounts can still overflow when they are squared.
        Real finite_charge(Real x)
        {
            if (!std::isfinite(x))
                refuse("a charge is not finite: the amounts are too large");
            return x;
        }

        bool is_credit(RiskClass c)
        {
            return c == RiskClass::CsrNonSecuritisation || c == RiskClass::CsrSecuritisationNonCtp ||
                   c == RiskClass::CsrSecuritisationCtp;
        }

        template <class Bucket>
        const Bucket &find(const std::vector<Bucket> &buckets, const std::string &id, const RuleSet &rules,
                           RiskClass c)
        {
            for (const Bucket &b : buckets)
                if (b.id == id)
                    return b;
            refuse("no " + std::string(name(c)) + " bucket '" + id + "' in the rule set " + rules.name);
        }

        /// The currencies of ISO 4217, with the two that joined the euro after
        /// the EBA's portfolios were written (BGN, HRK). An unknown code would
        /// otherwise be charged as an illiquid currency of its own.
        constexpr std::string_view currencies =
            "AED AFN ALL AMD ANG AOA ARS AUD AWG AZN BAM BBD BDT BGN BHD BIF BMD BND BOB BRL BSD BTN BWP "
            "BYN BZD CAD CDF CHF CLP CNY COP CRC CUP CVE CZK DJF DKK DOP DZD EGP ERN ETB EUR FJD FKP GBP "
            "GEL GHS GIP GMD GNF GTQ GYD HKD HNL HRK HTG HUF IDR ILS INR IQD IRR ISK JMD JOD JPY KES KGS "
            "KHR KMF KPW KRW KWD KYD KZT LAK LBP LKR LRD LSL LYD MAD MDL MGA MKD MMK MNT MOP MRU MUR MVR "
            "MWK MXN MYR MZN NAD NGN NIO NOK NPR NZD OMR PAB PEN PGK PHP PKR PLN PYG QAR RON RSD RUB RWF "
            "SAR SBD SCR SDG SEK SGD SHP SLE SOS SRD SSP STN SVC SYP SZL THB TJS TMT TND TOP TRY TTD TWD "
            "TZS UAH UGX USD UYU UZS VES VND VUV WST XAF XCD XCG XOF XPF YER ZAR ZMW ZWG ";

        void check_currency(const std::string &code)
        {
            if (code.size() != 3 || code.find(' ') != std::string::npos ||
                currencies.find(code + " ") == std::string_view::npos)
                refuse("'" + code + "' is not a currency code of ISO 4217");
        }

        /// A field the class and measure of an entry do not have.
        void refuse_if(bool set, const Sensitivity &s, const char *field)
        {
            if (set)
                refuse(std::string("a ") + name(s.risk_class) + (s.measure == Measure::Vega ? " vega" : " delta") +
                       " has no " + field);
        }
        bool given(Time t)
        {
            return std::isfinite(t) && t != 0.0;
        }

        /// "USD_EUR" and "EUR_USD" are one volatility: alphabetical order.
        std::string currency_pair(const std::string &pair)
        {
            if (pair.size() != 7 || pair[3] != '_')
                refuse("an FX vega bucket is a currency pair such as EUR_USD, not '" + pair + "'");
            const std::pair<std::string, std::string> codes = std::minmax(pair.substr(0, 3), pair.substr(4));
            const auto &[a, b] = codes;
            check_currency(a);
            check_currency(b);
            if (a == b)
                refuse("'" + pair + "' is not a pair of two currencies");
            return a + "_" + b;
        }

        std::size_t tenor_index(const std::vector<Time> &prescribed, Time t, const char *what)
        {
            const auto it = std::find(prescribed.begin(), prescribed.end(), t);
            if (it == prescribed.end())
                refuse(std::string(what) + " of " + std::to_string(t) +
                       " years is not one of the prescribed tenors; assign the sensitivity to them first");
            return static_cast<std::size_t>(it - prescribed.begin());
        }

        /// What identifies a delta or vega risk factor inside its bucket.
        using Key = std::tuple<Factor, std::string, Time, Time, std::string>;

        /// The factor of a sensitivity, in a canonical form where what the
        /// text does not distinguish is left empty: two sensitivities net if
        /// and only if their canonical forms are equal. Validates the entry.
        Sensitivity canonical(const RuleSet &rules, const Sensitivity &s)
        {
            Sensitivity f;
            f.risk_class = s.risk_class;
            f.measure = s.measure;
            f.bucket = s.bucket;
            const bool vega = s.measure == Measure::Vega;
            const bool girr = s.risk_class == RiskClass::Girr;
            const bool has_tenor = vega || is_credit(s.risk_class) ||
                                   s.risk_class == RiskClass::Commodity || (girr && s.factor == Factor::Yield);
            refuse_if(!has_tenor && given(s.tenor), s, "tenor");
            refuse_if(!(vega && girr && s.factor == Factor::Yield) && given(s.underlying_tenor), s,
                      "underlying tenor for this factor");
            refuse_if(s.risk_class != RiskClass::Commodity && !s.location.empty(), s, "location");
            refuse_if(s.risk_class == RiskClass::Fx && !s.name.empty(), s, "name: its bucket says what it is to");
            // The other two credit classes have one weight per bucket.
            refuse_if((s.risk_class != RiskClass::CsrNonSecuritisation || vega) && s.best_quality_covered_bond, s,
                      "covered bond of the best quality");
            const auto expect = [&](std::initializer_list<Factor> allowed)
            {
                if (std::find(allowed.begin(), allowed.end(), s.factor) == allowed.end())
                    refuse(std::string("this kind of factor does not exist for ") + (vega ? "vega " : "delta ") +
                           name(s.risk_class));
                f.factor = s.factor;
            };
            const auto need_name = [&](const char *what)
            {
                if (s.name.empty())
                    refuse(std::string(name(s.risk_class)) + ": a sensitivity names no " + what);
                f.name = s.name;
            };
            if (vega)
            {
                tenor_index(rules.vega.tenors, s.tenor, "an option maturity");
                f.tenor = s.tenor;
            }
            switch (s.risk_class)
            {
                case RiskClass::Girr:
                    check_currency(s.bucket);
                    expect({Factor::Yield, Factor::Inflation, Factor::Basis});
                    if (vega)
                    {
                        // The curve is not a dimension (MAR21.8(4)); inflation
                        // and basis have the option maturity only (FAQ4).
                        if (s.factor == Factor::Yield)
                        {
                            tenor_index(rules.vega.tenors, s.underlying_tenor, "a residual maturity");
                            f.underlying_tenor = s.underlying_tenor;
                            break;
                        }
                        // The delta correlation needs the delta factor.
                        if (!rules.vega.girr_delta_correlation)
                            break;
                    }
                    if (s.factor == Factor::Yield)
                    {
                        need_name("curve");
                        tenor_index(rules.girr.tenors, s.tenor, "a GIRR tenor");
                        f.tenor = s.tenor;
                    }
                    else if (s.factor == Factor::Inflation)
                    {
                        if (!rules.girr.one_inflation_factor)
                            f.name = s.name;
                    }
                    else if (s.name != "USD" && s.name != "EUR")
                        refuse("a cross-currency basis is over USD or over EUR (MAR21.8(3))");
                    else
                        f.name = s.name;
                    break;
                case RiskClass::CsrNonSecuritisation:
                case RiskClass::CsrSecuritisationNonCtp:
                case RiskClass::CsrSecuritisationCtp:
                    find(credit_rules(rules, s.risk_class).buckets, s.bucket, rules, s.risk_class);
                    need_name(s.risk_class == RiskClass::CsrSecuritisationNonCtp ? "tranche" : "issuer");
                    if (vega) // MAR21.94 FAQ1: the name and the option maturity
                        expect({Factor::None});
                    else
                    {
                        expect({Factor::Bond, Factor::Cds});
                        tenor_index(credit_rules(rules, s.risk_class).tenors, s.tenor, "a credit spread tenor");
                        f.tenor = s.tenor;
                    }
                    break;
                case RiskClass::Equity:
                    find(rules.equity.buckets, s.bucket, rules, s.risk_class);
                    need_name("issuer");
                    if (vega) // no vega for repo rates (MAR21.12(2)(b))
                        expect({Factor::None});
                    else
                        expect({Factor::Spot, Factor::Repo});
                    break;
                case RiskClass::Commodity:
                    find(rules.commodity.buckets, s.bucket, rules, s.risk_class);
                    need_name("commodity");
                    expect({Factor::None});
                    if (!vega) // MAR21.94 FAQ1: a vega has no location
                    {
                        tenor_index(rules.commodity.tenors, s.tenor, "a commodity tenor");
                        f.tenor = s.tenor;
                        f.location = s.location;
                    }
                    break;
                case RiskClass::Fx:
                    expect({Factor::None});
                    if (vega)
                        f.bucket = currency_pair(s.bucket);
                    else
                        check_currency(s.bucket);
                    break;
            }
            return f;
        }

        Key key(const Sensitivity &f)
        {
            return {f.factor, f.name, f.tenor, f.underlying_tenor, f.location};
        }

        /// exp(-α |s - t| / min(s, t)): MAR21.46 footnote 13, MAR21.93.
        Real maturity_correlation(Real alpha, Time s, Time t)
        {
            return s == t ? 1.0 : std::exp(-alpha * std::abs(s - t) / std::min(s, t));
        }

        /// Between two names of a bucket: two issuers, two commodities.
        Real name_correlation(const RuleSet &rules, RiskClass c, const std::string &bucket)
        {
            switch (c)
            {
                case RiskClass::CsrNonSecuritisation:
                case RiskClass::CsrSecuritisationNonCtp:
                case RiskClass::CsrSecuritisationCtp:
                    return find(credit_rules(rules, c).buckets, bucket, rules, c).name_correlation;
                case RiskClass::Equity:
                    return find(rules.equity.buckets, bucket, rules, c).name_correlation;
                case RiskClass::Commodity:
                    return find(rules.commodity.buckets, bucket, rules, c).name_correlation;
                default:
                    return 1.0; // one underlying per bucket
            }
        }

        /// The "other sector" buckets, where the absolute values add up
        /// (MAR21.56, 21.79; Art. 325ai(2), 325aq(5), 325g(5)).
        bool adds_absolute_values(const RuleSet &rules, RiskClass c, const std::string &bucket)
        {
            if (is_credit(c))
                return find(credit_rules(rules, c).buckets, bucket, rules, c).other_sector;
            if (c == RiskClass::Equity)
                return find(rules.equity.buckets, bucket, rules, c).other_sector;
            return false;
        }

        /// The band of the other currency of a pair with the euro, when that
        /// currency is in ERM II; 0 otherwise.
        Real erm2_band(const RuleSet &rules, const std::string &a, const std::string &b)
        {
            if (a != "EUR" && b != "EUR")
                return 0.0;
            const auto it = rules.erm2.bands.find(a == "EUR" ? b : a);
            return it == rules.erm2.bands.end() ? 0.0 : it->second;
        }

        Real fx_risk_weight(const RuleSet &rules, const std::string &currency, const std::string &reporting)
        {
            if (currency == reporting)
                refuse("there is no FX risk factor for the reporting currency itself, " + reporting);
            if (const Real band = erm2_band(rules, currency, reporting); band > 0.0) // Art. 325av(2), (3)
                return band < rules.erm2.standard_band ? band : rules.erm2.standard_risk_weight;
            const auto liquid = [&](const std::string &x)
            { return rules.fx.liquid_currencies.contains(x); };
            const bool reduced = (liquid(currency) && liquid(reporting)) ||
                                 rules.fx.liquid_pairs.contains(std::minmax(currency, reporting));
            return reduced ? rules.fx.risk_weight / std::sqrt(2.0) : rules.fx.risk_weight;
        }

        /// 1 / sqrt(2) for the currencies of MAR21.44, Art. 325ae(3) and US § .209(b)(1)(iv), those
        /// in ERM II included (Art. 325bd(5a)).
        Real girr_liquidity_factor(const RuleSet &rules, const std::string &currency, const std::string &reporting)
        {
            const bool reduced = (rules.girr.reporting_currency_is_liquid && currency == reporting) ||
                                 rules.girr.liquid_currencies.contains(currency) || rules.erm2.bands.contains(currency);
            return reduced ? 1.0 / std::sqrt(2.0) : 1.0;
        }

        Real risk_weight(const RuleSet &rules, const std::string &reporting, const Sensitivity &s)
        {
            if (s.measure == Measure::Vega) // MAR21.92, Art. 325ax(2)
                return s.risk_class == RiskClass::Equity
                           ? find(rules.equity.buckets, s.bucket, rules, s.risk_class).vega_risk_weight
                           : rules.vega.risk_weight;
            switch (s.risk_class)
            {
                case RiskClass::Girr:
                {
                    const Real rw = s.factor == Factor::Yield
                                        ? rules.girr.risk_weights[tenor_index(rules.girr.tenors, s.tenor, "a GIRR tenor")]
                                        : rules.girr.flat_risk_weight;
                    return rw * girr_liquidity_factor(rules, s.bucket, reporting);
                }
                case RiskClass::CsrNonSecuritisation:
                case RiskClass::CsrSecuritisationNonCtp:
                case RiskClass::CsrSecuritisationCtp:
                {
                    const CsrBucket &b = find(credit_rules(rules, s.risk_class).buckets, s.bucket, rules, s.risk_class);
                    return s.best_quality_covered_bond ? b.best_quality_risk_weight : b.risk_weight;
                }
                case RiskClass::Equity:
                {
                    const EquityBucket &b = find(rules.equity.buckets, s.bucket, rules, s.risk_class);
                    return s.factor == Factor::Spot ? b.spot_risk_weight : b.repo_risk_weight;
                }
                case RiskClass::Commodity:
                    return find(rules.commodity.buckets, s.bucket, rules, s.risk_class).risk_weight;
                case RiskClass::Fx:
                    return fx_risk_weight(rules, s.bucket, reporting);
            }
            refuse("unknown risk class");
        }

        // The correlations below take canonical factors of one bucket.

        /// Between a yield curve, an inflation curve and a basis, whatever the
        /// tenors (MAR21.47 to 21.49, Art. 325af).
        Real girr_factor_correlation(const GirrRules &g, const Sensitivity &a, const Sensitivity &b)
        {
            if (a.factor == Factor::Basis || b.factor == Factor::Basis)
                return a.factor == b.factor && a.name == b.name ? 1.0 : g.basis_correlation;
            if (a.factor != b.factor)
                return g.inflation_correlation;
            return a.name == b.name ? 1.0 : g.curve_correlation;
        }

        Real delta_rho(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b)
        {
            const Real same_name = a.name == b.name ? 1.0 : name_correlation(rules, a.risk_class, a.bucket);
            switch (a.risk_class)
            {
                case RiskClass::Girr:
                {
                    const GirrRules &g = rules.girr;
                    const Real curve = girr_factor_correlation(g, a, b);
                    if (a.factor != Factor::Yield || b.factor != Factor::Yield || a.tenor == b.tenor)
                        return curve;
                    Real tenor = std::max(maturity_correlation(g.theta, a.tenor, b.tenor), g.correlation_floor);
                    if (g.tenor_correlation_rounded_to_table)
                        tenor = std::round(tenor * 1000.0) / 1000.0;
                    return curve * tenor;
                }
                case RiskClass::CsrNonSecuritisation:
                case RiskClass::CsrSecuritisationNonCtp:
                case RiskClass::CsrSecuritisationCtp:
                {
                    const CsrRules &credit = credit_rules(rules, a.risk_class);
                    return same_name * (a.tenor == b.tenor ? 1.0 : credit.tenor_correlation) *
                           (a.factor == b.factor ? 1.0 : credit.basis_correlation);
                }
                case RiskClass::Equity:
                    return same_name * (a.factor == b.factor ? 1.0 : rules.equity.spot_repo_correlation);
                case RiskClass::Commodity:
                    return same_name *
                           (a.tenor == b.tenor
                                ? 1.0
                                : find(rules.commodity.buckets, a.bucket, rules, a.risk_class).tenor_correlation) *
                           (a.location == b.location ? 1.0 : rules.commodity.location_correlation);
                case RiskClass::Fx:
                    return 1.0;
            }
            refuse("unknown risk class");
        }

        Real vega_rho(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b)
        {
            Real rho = maturity_correlation(rules.vega.alpha, a.tenor, b.tenor);
            if (a.risk_class == RiskClass::Girr)
            {
                // MAR21.93. The volatilities of inflation and of the basis have
                // no residual maturity (MAR21.8 FAQ4), so that term drops out;
                // the paragraph brings in no delta correlation, which MAR21.94
                // does for the other classes only. The banks apply one: the
                // default of the rule set, an option.
                if (a.factor == Factor::Yield && b.factor == Factor::Yield)
                    rho *= maturity_correlation(rules.vega.alpha, a.underlying_tenor, b.underlying_tenor);
                else if (rules.vega.girr_delta_correlation)
                    rho *= girr_factor_correlation(rules.girr, a, b);
            }
            else if (a.name != b.name) // MAR21.94 and its FAQ1
                rho *= name_correlation(rules, a.risk_class, a.bucket);
            return std::min(rho, 1.0);
        }

        /// Buckets whose charge is added to that of the class, outside the root
        /// (MAR21.71; Art. 325ao(2) of the CRR and of the UK).
        bool added_apart(const RuleSet &rules, RiskClass c, const std::string &bucket)
        {
            return is_credit(c) && credit_rules(rules, c).other_sector_added && adds_absolute_values(rules, c, bucket);
        }

        /// Takes these buckets out of `buckets`, and returns the sum of their K_b.
        Real take_apart(const RuleSet &rules, RiskClass c, std::vector<BucketCharge> &buckets,
                        std::vector<BucketCharge> &apart)
        {
            Real sum = 0.0;
            for (auto it = buckets.begin(); it != buckets.end();)
            {
                if (!added_apart(rules, c, it->bucket))
                {
                    ++it;
                    continue;
                }
                sum += it->k;
                apart.push_back(std::move(*it));
                it = buckets.erase(it);
            }
            return sum;
        }

        /// The charge of a class from its buckets' K_b and S_b, without the
        /// square root.
        template <class Gamma>
        Real across_buckets(const std::vector<BucketCharge> &buckets, Gamma gamma)
        {
            Real sum = 0.0;
            for (std::size_t i = 0; i < buckets.size(); ++i)
            {
                sum += buckets[i].k * buckets[i].k;
                for (std::size_t j = 0; j < i; ++j)
                    sum += 2.0 * gamma(buckets[i], buckets[j]) * buckets[i].s * buckets[j].s;
            }
            return sum;
        }

        struct Weighted
        {
            Sensitivity factor;
            Real ws = 0.0;
        };
        using WeightedBuckets = std::map<std::string, std::map<Key, Weighted>>;

        Charge linear_charge(const RuleSet &rules, RiskClass c, Measure m, const WeightedBuckets &buckets,
                             Scenario scenario)
        {
            Charge out;
            for (const auto &[id, factors] : buckets)
            {
                std::vector<const Weighted *> w;
                BucketCharge b;
                b.bucket = id;
                Real sum = 0.0, absolute = 0.0;
                for (const auto &entry : factors)
                {
                    const Weighted &x = entry.second;
                    sum += x.ws * x.ws;
                    for (const Weighted *y : w)
                    {
                        const Real rho = m == Measure::Vega ? vega_rho(rules, x.factor, y->factor)
                                                            : delta_rho(rules, x.factor, y->factor);
                        sum += 2.0 * scenario_correlation(rho, scenario) * x.ws * y->ws;
                    }
                    w.push_back(&x);
                    b.s += x.ws;
                    absolute += std::abs(x.ws);
                }
                b.k = adds_absolute_values(rules, c, id) ? absolute
                                                         : std::sqrt(std::max(sum, 0.0));
                out.buckets.push_back(std::move(b));
            }
            std::vector<BucketCharge> apart;
            const Real added = take_apart(rules, c, out.buckets, apart);
            const auto gamma = [&](const BucketCharge &b, const BucketCharge &d)
            { return scenario_correlation(cross_bucket_correlation(rules, c, b.bucket, d.bucket), scenario); };
            Real sum = across_buckets(out.buckets, gamma);
            if (sum < 0.0) // MAR21.4(5)(b), Art. 325f(8)
            {
                out.alternative_s = true;
                for (BucketCharge &b : out.buckets)
                    b.s = std::max(std::min(b.s, b.k), -b.k);
                sum = across_buckets(out.buckets, gamma);
            }
            // The text states no floor here, and one is needed: the prescribed
            // correlations between buckets are not positive semi-definite (credit
            // in Basel, equity and credit in the high scenario), so the sum can
            // stay negative with the alternative S_b (WP 37, "Readings").
            out.floored = sum < 0.0;
            out.value = finite_charge(std::sqrt(std::max(sum, 0.0)) + added);
            std::move(apart.begin(), apart.end(), std::back_inserter(out.buckets));
            return out;
        }

        using CurvatureBuckets = std::map<std::string, std::map<std::string, CurvatureLoss>>;

        Charge curvature_charge(const RuleSet &rules, RiskClass c, const CurvatureBuckets &buckets, Scenario scenario)
        {
            const auto psi = [](Real x, Real y)
            { return x < 0.0 && y < 0.0 ? 0.0 : 1.0; };
            Charge out;
            for (const auto &[id, factors] : buckets)
            {
                // MAR21.100: only the name is a dimension, and its correlation
                // is squared before the scenario applies.
                // Two curves of a currency, where they are two factors, have a
                // figure of their own (US § .209(d)(3)(i)).
                const Real delta_correlation = name_correlation(rules, c, id);
                const Real squared = c == RiskClass::Girr ? rules.girr.curvature_curve_correlation.value_or(1.0)
                                                          : delta_correlation * delta_correlation;
                const Real rho = scenario_correlation(squared, scenario);
                const bool absolute = adds_absolute_values(rules, c, id);
                const auto side = [&](Real CurvatureLoss::*cvr)
                {
                    BucketCharge b;
                    b.bucket = id;
                    Real squares = 0.0, positive = 0.0;
                    std::vector<Real> seen;
                    for (const auto &entry : factors)
                    {
                        const Real x = entry.second.*cvr;
                        const Real p = std::max(x, 0.0);
                        squares += p * p;
                        for (Real y : seen)
                            squares += 2.0 * rho * x * y * psi(x, y);
                        seen.push_back(x);
                        positive += p;
                        b.s += x;
                    }
                    // Before the choice of a side, where a comparison with a
                    // NaN would quietly pick the other one.
                    b.k = finite_charge(absolute ? positive : std::sqrt(std::max(squares, 0.0)));
                    return b;
                };
                BucketCharge up = side(&CurvatureLoss::up);
                BucketCharge down = side(&CurvatureLoss::down);
                up.upward = true;
                // MAR21.5(3)(a)(iii): on a tie, the larger sum of CVR decides.
                const bool upward = up.k > down.k || (up.k == down.k && up.s > down.s);
                out.buckets.push_back(upward ? std::move(up) : std::move(down));
            }
            std::vector<BucketCharge> apart;
            const Real added = take_apart(rules, c, out.buckets, apart);
            const Real sum = across_buckets(
                out.buckets,
                [&](const BucketCharge &b, const BucketCharge &d)
                {
                    const Real g = cross_bucket_correlation(rules, c, b.bucket, d.bucket); // squared: MAR21.101
                    return scenario_correlation(g * g, scenario) * psi(b.s, d.s);
                });
            out.floored = sum < 0.0;
            out.value = finite_charge(std::sqrt(std::max(sum, 0.0)) + added);
            std::move(apart.begin(), apart.end(), std::back_inserter(out.buckets));
            return out;
        }

        Sensitivity checked_pair(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b, Sensitivity &other,
                                 Measure m)
        {
            if (a.measure != m || b.measure != m)
                refuse("the two sensitivities are not both of the measure asked for");
            const Sensitivity x = canonical(rules, a);
            other = canonical(rules, b);
            if (x.risk_class != other.risk_class || x.bucket != other.bucket)
                refuse("the two sensitivities are not in one bucket");
            if (adds_absolute_values(rules, x.risk_class, x.bucket))
                refuse("no correlation applies in the other sector bucket (MAR21.56, MAR21.79)");
            return x;
        }
    } // namespace

    Real scenario_correlation(Real correlation, Scenario scenario)
    {
        switch (scenario)
        {
            case Scenario::Low:
                return std::max(2.0 * correlation - 1.0, 0.75 * correlation);
            case Scenario::Medium:
                return correlation;
            case Scenario::High:
                return std::min(1.25 * correlation, 1.0);
        }
        refuse("unknown correlation scenario");
    }

    Real cross_bucket_correlation(const RuleSet &rules, RiskClass c, const std::string &b, const std::string &d)
    {
        if (b == d)
            return 1.0;
        switch (c)
        {
            case RiskClass::Girr:
            {
                const Real band = erm2_band(rules, b, d);
                return band > 0.0 && band < rules.erm2.standard_band ? rules.erm2.cross_bucket
                                                                     : rules.girr.cross_bucket;
            }
            case RiskClass::CsrNonSecuritisation:
            case RiskClass::CsrSecuritisationNonCtp:
            case RiskClass::CsrSecuritisationCtp:
            {
                const CsrRules &credit = credit_rules(rules, c);
                const CsrBucket &x = find(credit.buckets, b, rules, c), &y = find(credit.buckets, d, rules, c);
                const bool differ = x.quality != CreditQuality::None && y.quality != CreditQuality::None &&
                                    x.quality != y.quality;
                return (differ ? credit.rating_correlation : 1.0) * credit.sector_correlations[x.sector][y.sector];
            }
            case RiskClass::Equity:
            {
                const EquityBucket &x = find(rules.equity.buckets, b, rules, c),
                                   &y = find(rules.equity.buckets, d, rules, c);
                if (x.other_sector || y.other_sector)
                    return 0.0;
                if (x.index && y.index)
                    return rules.equity.cross_index_buckets;
                return x.index || y.index ? rules.equity.cross_index_and_sector : rules.equity.cross_bucket;
            }
            case RiskClass::Commodity:
                return find(rules.commodity.buckets, b, rules, c).other || find(rules.commodity.buckets, d, rules, c).other
                           ? 0.0
                           : rules.commodity.cross_bucket;
            case RiskClass::Fx:
                return rules.fx.cross_bucket;
        }
        refuse("unknown risk class");
    }

    Real delta_correlation(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b)
    {
        Sensitivity y;
        const Sensitivity x = checked_pair(rules, a, b, y, Measure::Delta);
        return key(x) == key(y) ? 1.0 : delta_rho(rules, x, y);
    }

    Real vega_correlation(const RuleSet &rules, const Sensitivity &a, const Sensitivity &b)
    {
        Sensitivity y;
        const Sensitivity x = checked_pair(rules, a, b, y, Measure::Vega);
        return key(x) == key(y) ? 1.0 : vega_rho(rules, x, y);
    }

    CurvatureLoss curvature_loss(const Revaluation &r)
    {
        const Real linear = r.risk_weight * r.delta;
        return {-(r.value_up - r.value - linear), -(r.value_down - r.value + linear)};
    }

    Real curvature_risk_weight(const RuleSet &rules, const std::string &reporting, RiskClass c,
                               const std::string &bucket)
    {
        switch (c)
        {
            case RiskClass::Girr:
                check_currency(bucket);
                return *std::max_element(rules.girr.risk_weights.begin(), rules.girr.risk_weights.end()) *
                       girr_liquidity_factor(rules, bucket, reporting);
            case RiskClass::CsrNonSecuritisation:
            case RiskClass::CsrSecuritisationNonCtp:
            case RiskClass::CsrSecuritisationCtp:
                return find(credit_rules(rules, c).buckets, bucket, rules, c).risk_weight;
            case RiskClass::Equity:
                return find(rules.equity.buckets, bucket, rules, c).spot_risk_weight;
            case RiskClass::Commodity:
                return find(rules.commodity.buckets, bucket, rules, c).risk_weight;
            case RiskClass::Fx:
                check_currency(bucket);
                return fx_risk_weight(rules, bucket, reporting);
        }
        refuse("unknown risk class");
    }

    Capital capital(const RuleSet &rules, const std::string &reporting,
                    const std::vector<Sensitivity> &sensitivities, const std::vector<CurvatureExposure> &curvature)
    {
        check_currency(reporting);
        for (const auto &entry : rules.erm2.bands)
            check_currency(entry.first);
        std::array<std::array<WeightedBuckets, 2>, risk_class_count> linear;
        std::array<CurvatureBuckets, risk_class_count> bent;

        for (const Sensitivity &s : sensitivities)
        {
            const Sensitivity f = canonical(rules, s);
            Sensitivity weighing = f;
            weighing.best_quality_covered_bond = s.best_quality_covered_bond;
            const Real ws = risk_weight(rules, reporting, weighing) * finite(s.amount);
            Weighted &w =
                linear[static_cast<std::size_t>(f.risk_class)][static_cast<std::size_t>(f.measure)][f.bucket][key(f)];
            w.factor = f;
            w.ws += ws;
        }
        for (const CurvatureExposure &x : curvature)
        {
            curvature_risk_weight(rules, reporting, x.risk_class, x.bucket); // validates the bucket
            const bool named = is_credit(x.risk_class) || x.risk_class == RiskClass::Equity ||
                               x.risk_class == RiskClass::Commodity;
            const bool curves = x.risk_class == RiskClass::Girr && rules.girr.curvature_curve_correlation.has_value();
            if (named && x.name.empty())
                refuse(std::string(name(x.risk_class)) + ": a curvature exposure has no name");
            if (!named && !curves && !x.name.empty())
                refuse(std::string("a ") + name(x.risk_class) + " curvature exposure has no name: its bucket says what it is to");
            if (x.fx_without_reporting_currency && x.risk_class != RiskClass::Fx)
                refuse("the 1.5 scalar of MAR21.98 is for FX curvature only");
            const Real scalar = x.fx_without_reporting_currency ? rules.fx.curvature_scalar : 1.0;
            auto &factors = bent[static_cast<std::size_t>(x.risk_class)][x.bucket];
            // One curve for the whole currency is an election (US § .209(d)(1)).
            if (curves && !factors.empty() && factors.begin()->first.empty() != x.name.empty())
                refuse(x.bucket + ": curvature exposures with and without a curve");
            CurvatureLoss &sum = factors[x.name];
            sum.up += finite(x.up) / scalar;
            sum.down += finite(x.down) / scalar;
        }

        Capital out;
        for (Scenario scenario : scenarios)
        {
            ScenarioCharges &result = out.scenarios[static_cast<std::size_t>(scenario)];
            for (RiskClass c : risk_classes)
            {
                const auto i = static_cast<std::size_t>(c);
                ClassCharges &charges = result.classes[i];
                charges.delta = linear_charge(rules, c, Measure::Delta, linear[i][0], scenario);
                charges.vega = linear_charge(rules, c, Measure::Vega, linear[i][1], scenario);
                charges.curvature = curvature_charge(rules, c, bent[i], scenario);
                result.total += charges.total();
            }
            finite_charge(result.total);
            if (scenario == scenarios.front() || result.total > out.of(out.binding).total)
                out.binding = scenario;
        }
        out.requirement = rules.multiplier * out.of(out.binding).total;
        return out;
    }

} // namespace quantModeling::frtb
