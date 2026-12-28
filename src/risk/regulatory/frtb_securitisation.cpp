#include "quantModeling/risk/regulatory/frtb_securitisation.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace quantModeling::frtb
{
    namespace
    {
        constexpr Real full_weight = 12.5; // 1250 %
        constexpr Real capital_ratio = 0.08;

        [[noreturn]] void refuse(const std::string &what)
        {
            throw InvalidInput("FRTB securitisation: " + what);
        }

        void check_share(Real x, const char *what)
        {
            if (!(x >= 0.0 && x <= 1.0))
                refuse(std::string(what) + " must be in [0, 1]");
        }

        void check(const RuleSet &rules, const Tranche &t)
        {
            check_share(t.attachment, "the attachment point");
            check_share(t.detachment, "the detachment point");
            if (t.detachment < t.attachment || t.detachment == 0.0)
                refuse("the detachment point is not above the attachment point");
            if (t.simple && !rules.securitisation.sa_simple_p)
                refuse("the rule set " + rules.name + " sets no simple securitisation apart");
            if (t.simple && t.resecuritisation) // CRE40.67 and Art. 243 exclude it
                refuse("a resecuritisation is not a simple securitisation");
        }

        /// The supervisory formula: CRE41.11, 41.13, 44.23, 44.24; Art. 259(1), 261(1); US § .133(a).
        Real formula_weight(const Tranche &t, Real k, Real p)
        {
            if (t.detachment <= k)
                return full_weight;
            if (k <= 0.0)
                return 0.0; // the limit: the floor applies
            const Real a = -1.0 / (p * k);
            const Real l = std::max(t.attachment - k, 0.0);
            const Real width = t.detachment - std::max(t.attachment, k);
            // A tranche without thickness is the limit, which the UK prints:
            // 12.5 e^{a u} (Art. 259(1), 261(1)).
            const Real x = a * width;
            const Real k_ssfa = std::exp(a * l) * (width > 0.0 ? std::expm1(x) / x : 1.0);
            if (t.attachment >= k)
                return full_weight * k_ssfa;
            const Real thickness = t.detachment - t.attachment;
            return full_weight * ((k - t.attachment) + width * k_ssfa) / thickness;
        }

        Real floored(const SecuritisationRules &r, const Tranche &t, Real weight)
        {
            const Real floor = t.resecuritisation     ? r.resecuritisation_floor
                               : t.simple && t.senior ? r.simple_senior_floor
                                                      : r.floor;
            return std::max(weight, floor);
        }

        /// A + B / N + C K + D LGD + E M (CRE44.17, Art. 259(1); UK Art. 261(1)
        /// with K_A).
        Real p_of_pool(const SecuritisationRules &r, const Tranche &t, const SecuritisedPool &pool, Real k,
                       Time maturity)
        {
            if (!(pool.effective_number >= 1.0) || !std::isfinite(pool.effective_number))
                refuse("p needs the effective number of exposures, 1 or more");
            check_share(pool.loss_given_default, "the loss given default of the pool");
            const std::size_t row = pool.retail ? (t.senior ? 4 : 5)
                                                : (t.senior ? 0 : 2) + (pool.effective_number < r.granular_from ? 1 : 0);
            const auto &[a, b, c, d, e] = r.p_coefficients.at(row);
            const Real p = a + b / pool.effective_number + c * k + d * pool.loss_given_default + e * maturity;
            return t.simple ? 0.5 * p : p; // CRE44.28, Art. 260; UK Art. 262
        }

        struct Net
        {
            std::string bucket;
            Real long_side = 0.0, short_side = 0.0; ///< Scaled by the maturity.
            Real weight = 0.0;
            Real amount() const { return long_side - short_side; }
        };

        /// Adds an exposure to its group: what differs by the maturity only.
        void add(const DefaultRules &rules, Net &net, const std::string &bucket, const std::string &what, Real value,
                 Time maturity, Real weight)
        {
            if (!std::isfinite(value))
                refuse(what + ": the value is not finite");
            if (!(maturity >= 0.0) || !std::isfinite(maturity))
                refuse(what + ": a maturity in years is needed");
            const bool first = net.bucket.empty();
            if (!first && net.bucket != bucket)
                refuse(what + ": in two buckets, " + net.bucket + " and " + bucket);
            if (!first && net.weight != weight)
                refuse(what + ": two weights for one exposure");
            net.bucket = bucket;
            net.weight = weight;
            // MAR22.30 and 22.39 with 22.15 to 22.18; Art. 325z(5), 325ac(4)(a) with 325x.
            const Real scaled = value * std::min(1.0, std::max(maturity, rules.maturity_floor));
            (scaled > 0.0 ? net.long_side : net.short_side) += std::abs(scaled);
        }

        Real banking_weight(const std::string &what, Real weight)
        {
            if (!(weight >= 0.0 && weight <= full_weight))
                refuse(what + ": the banking book's weight must be in [0, 12.5]: 12.5 is 1250 %");
            return capital_ratio * weight; // MAR22.34, 22.42; Art. 325aa(1), 325ad(1)(b)
        }

        Real hedge_benefit_ratio(Real net_long, Real net_short)
        {
            return net_long > 0.0 ? net_long / (net_long + net_short) : 0.0; // MAR22.23, Art. 325y(4)
        }

        struct Sums
        {
            Real net_long = 0.0, net_short = 0.0, weighted_long = 0.0, weighted_short = 0.0;
        };
        template <class Key>
        std::map<std::string, Sums> by_bucket(const std::map<Key, Net> &nets)
        {
            std::map<std::string, Sums> out;
            for (const auto &entry : nets)
            {
                const Net &n = entry.second;
                Sums &s = out[n.bucket];
                const Real x = n.amount();
                (x > 0.0 ? s.net_long : s.net_short) += std::abs(x);
                (x > 0.0 ? s.weighted_long : s.weighted_short) += n.weight * std::abs(x);
            }
            return out;
        }

        void check_finite(Real x)
        {
            if (!std::isfinite(x))
                refuse("a charge is not finite: the amounts are too large");
        }
    } // namespace

    Real standardised_tranche_weight(const RuleSet &rules, const Tranche &t, const SecuritisedPool &pool, bool p_from_pool)
    {
        const SecuritisationRules &r = rules.securitisation;
        check(rules, t);
        check_share(pool.capital_charge, "the capital charge of the pool");
        check_share(pool.delinquent_share, "the delinquent share of the pool");
        check_share(pool.unknown_share, "the share of the pool of unknown status");
        if (t.resecuritisation && !r.resecuritisation_delinquency && (pool.delinquent_share != 0.0 || pool.unknown_share != 0.0))
            refuse("W is 0 for a pool of securitisations (CRE41.16(2), Art. 269(1)(a))");
        if (pool.unknown_share > 0.0 && !r.unknown_delinquency_limit)
            refuse("the rule set " + rules.name + " has no rule for exposures of unknown delinquency status");
        if (pool.unknown_share > 0.0 && pool.unknown_share > *r.unknown_delinquency_limit)
            return full_weight; // CRE41.10, Art. 261(2)
        // CRE41.8 and 41.9, Art. 261(2), US § .133(b).
        const Real known = (1.0 - pool.delinquent_share) * pool.capital_charge + 0.5 * pool.delinquent_share;
        const Real k = (1.0 - pool.unknown_share) * known + pool.unknown_share;

        Real p = t.resecuritisation ? r.sa_resecuritisation_p : t.simple ? *r.sa_simple_p
                                                                         : r.sa_p;
        if (p_from_pool)
        {
            const auto &bounds = t.simple ? r.sa_simple_formula_bounds : r.sa_formula_bounds;
            if (!bounds || t.resecuritisation)
                refuse("the rule set " + rules.name + " prescribes p for this tranche");
            if (!(pool.maturity >= 1.0 && pool.maturity <= 5.0))
                refuse("p from the pool needs the maturity of the tranche, one to five years (UK Art. 257)");
            p = std::clamp(p_of_pool(r, t, pool, k, pool.maturity), bounds->first, bounds->second);
        }
        else if (!std::isnan(pool.maturity))
            refuse("the maturity of the tranche counts only for p from the pool");
        return floored(r, t, formula_weight(t, k, p));
    }

    Real internal_tranche_weight(const RuleSet &rules, const Tranche &t, const SecuritisedPool &pool)
    {
        const SecuritisationRules &r = rules.securitisation;
        check(rules, t);
        if (r.p_coefficients.empty())
            refuse("the rule set " + rules.name + " has no internal ratings-based approach");
        if (t.resecuritisation)
            refuse("a resecuritisation takes the standardised approach (CRE40.48, Art. 269(1))");
        if (pool.delinquent_share != 0.0 || pool.unknown_share != 0.0)
            refuse("the internal ratings-based approach has no delinquent share: it is in the capital charge");
        if (!std::isnan(pool.maturity))
            refuse("the maturity is one year (MAR22.34(1), Art. 325aa(2))");
        check_share(pool.capital_charge, "the capital charge of the pool");
        const Real p = std::max(r.irba_p_floor, p_of_pool(r, t, pool, pool.capital_charge, 1.0));
        return floored(r, t, formula_weight(t, pool.capital_charge, p));
    }

    Real external_tranche_weight(const RuleSet &rules, const Tranche &t, const std::string &rating, bool short_term)
    {
        const SecuritisationRules &r = rules.securitisation;
        check(rules, t);
        if (r.ratings.empty())
            refuse("the rule set " + rules.name + " has no external ratings-based approach");
        if (t.resecuritisation)
            refuse("a resecuritisation takes the standardised approach (CRE40.48, Art. 269(1))");
        const auto find = [&](const auto &table)
        {
            const auto it = table.find(rating);
            if (it == table.end())
                refuse("no rating '" + rating + "' in the rule set " + rules.name);
            return it->second;
        };
        if (short_term)
            return find(r.short_ratings)[t.simple ? 1 : 0];
        const std::array<Real, 4> row = find(r.ratings);
        const Real senior = row[t.simple ? 2 : 0];
        if (t.senior)
            return senior;
        // CRE42.5(2), Art. 263(5), for the thickness; CRE42.7, Art. 263(6), for
        // the floors.
        const Real thin = row[t.simple ? 3 : 1] * (1.0 - std::min(t.detachment - t.attachment, 0.5));
        return std::max({thin, r.floor, senior});
    }

    Real senior_tranche_cap(const RuleSet &rules, const Tranche &t, Real weight, Real average)
    {
        check(rules, t);
        if (!t.senior || t.resecuritisation)
            refuse("the cap is for the senior tranche of a securitisation (CRE40.50, 41.19; Art. 267, 269(3))");
        if (!(average >= 0.0) || !(weight >= 0.0))
            refuse("a weight is negative or missing");
        return std::min(weight, std::max(average, rules.securitisation.senior_cap_floor));
    }

    std::pair<Real, Real> nth_to_default_points(int n, int names)
    {
        if (n < 1 || n > names)
            refuse("an Nth-to-default needs 1 <= N <= the number of names");
        return {static_cast<Real>(n - 1) / names, static_cast<Real>(n) / names};
    }

    const std::vector<std::string> &securitised_asset_classes()
    {
        static const std::vector<std::string> classes{
            "ABCP", "AUTO", "RMBS", "CREDIT_CARDS", "CMBS", "CLO", "CDO_SQUARED", "SME", "STUDENT_LOANS",
            "OTHER_RETAIL", "OTHER_WHOLESALE"};
        return classes;
    }

    const std::vector<std::string> &securitised_regions()
    {
        static const std::vector<std::string> regions{"ASIA", "EUROPE", "NORTH_AMERICA", "OTHER"};
        return regions;
    }

    SecuritisationCharge securitisation_default_charge(const RuleSet &rules,
                                                       const std::vector<SecuritisationExposure> &exposures)
    {
        const auto known = [](const std::vector<std::string> &names, const std::string &x)
        { return std::find(names.begin(), names.end(), x) != names.end(); };
        std::map<std::pair<std::string, std::string>, Net> nets;
        for (const SecuritisationExposure &x : exposures)
        {
            const std::string what = "pool '" + x.pool + "', tranche '" + x.tranche + "'";
            if (x.pool.empty() || x.tranche.empty())
                refuse(what + ": an exposure needs the names of its pool and of its tranche");
            const bool corporate = x.asset_class == "CORPORATE";
            if (corporate && !x.region.empty())
                refuse(what + ": the bucket of corporates takes all the regions (MAR22.31(1), Art. 325aa(4)(a))");
            if (!corporate && !known(securitised_asset_classes(), x.asset_class))
                refuse(what + ": unknown asset class '" + x.asset_class + "'");
            if (!corporate && !known(securitised_regions(), x.region))
                refuse(what + ": unknown region '" + x.region + "'");
            // The cap of a cash position at its fair value (MAR22.34(3),
            // Art. 325aa(3)) holds by itself: 8 % of 1250 % is 100 %.
            add(rules.default_risk, nets[{x.pool, x.tranche}], corporate ? x.asset_class : x.asset_class + "/" + x.region, what, x.value, x.maturity, banking_weight(what, x.risk_weight));
        }
        SecuritisationCharge out;
        for (const auto &[bucket, s] : by_bucket(nets))
        {
            DefaultBucketCharge c;
            c.net_long = s.net_long;
            c.net_short = s.net_short;
            c.hedge_benefit_ratio = hedge_benefit_ratio(s.net_long, s.net_short);
            // MAR22.33 with 22.25, Art. 325aa(6), US § .210(c)(3)(iii).
            c.requirement = std::max(s.weighted_long - c.hedge_benefit_ratio * s.weighted_short, 0.0);
            out.requirement += c.requirement; // MAR22.35, Art. 325aa(7)
            out.buckets.push_back({bucket, c});
        }
        check_finite(out.requirement);
        return out;
    }

    SecuritisationCharge correlation_trading_default_charge(const RuleSet &rules,
                                                            const std::vector<CorrelationTradingExposure> &exposures)
    {
        const SecuritisationRules &r = rules.securitisation;
        std::map<std::pair<std::string, std::string>, Net> nets;
        for (const CorrelationTradingExposure &x : exposures)
        {
            const std::string what = "index '" + x.index + "', '" + x.name + "'";
            if (x.index.empty() || x.name.empty())
                refuse(what + ": an exposure needs the names of its index and of its series, tranche or issuer");
            const bool tranched = !std::isnan(x.risk_weight);
            if (tranched != x.quality.empty())
                refuse(what + ": a tranche has a banking book weight, another product a credit quality, and not both");
            Real weight = 0.0;
            if (x.zero_weight &&
                (tranched || x.quality == "DEFAULTED" ||
                 (rules.default_risk.zero_weight_for_sovereigns_only && x.bucket != DefaultBucket::Sovereign)))
                refuse(what + ": the 0 % weight is not for a tranche, a defaulted name or, in the US, another than a sovereign");
            if (tranched)
                weight = banking_weight(what, x.risk_weight);
            else
            {
                // MAR22.43, Art. 325ad(1)(a), US § .210(d)(3)(iv)(D)(2).
                const auto bucket = rules.default_risk.risk_weights.find(x.bucket);
                if (bucket == rules.default_risk.risk_weights.end())
                    refuse(what + ": no bucket " + name(x.bucket) + " in the rule set " + rules.name);
                const auto it = bucket->second.find(x.quality);
                if (it == bucket->second.end())
                    refuse(what + ": no credit quality '" + x.quality + "' in the bucket " + name(x.bucket) +
                           " of the rule set " + rules.name);
                weight = it->second;
                if (r.ctp_loss_given_default)
                    weight *= x.quality == "DEFAULTED" ? rules.default_risk.defaulted_loss_given_default.value_or(1.0)
                                                       : loss_given_default(rules, x.seniority);
                if (x.zero_weight) // MAR22.7; Art. 325ad(1)(a) with 325y(2); US § .210(b)(3)(iv)
                    weight = 0.0;
            }
            add(rules.default_risk, nets[{x.index, x.name}], x.index, what, x.value, x.maturity, weight);
        }
        const std::map<std::string, Sums> buckets = by_bucket(nets);
        // MAR22.44, Art. 325ad(3): over the whole portfolio.
        Real net_long = 0.0, net_short = 0.0;
        for (const auto &entry : buckets)
        {
            net_long += entry.second.net_long;
            net_short += entry.second.net_short;
        }
        const Real ratio = hedge_benefit_ratio(net_long, net_short);
        SecuritisationCharge out;
        for (const auto &[index, s] : buckets)
        {
            Real charge = s.weighted_long - ratio * s.weighted_short; // MAR22.44: no floor
            if (r.ctp_bucket_floored)
                charge = std::max(charge, 0.0);
            out.requirement += std::max(charge, 0.0) + 0.5 * std::min(charge, 0.0); // MAR22.45, Art. 325ad(4)
            out.buckets.push_back({index, {s.net_long, s.net_short, ratio, charge}});
        }
        out.requirement = std::max(out.requirement, 0.0);
        check_finite(out.requirement);
        return out;
    }

} // namespace quantModeling::frtb
