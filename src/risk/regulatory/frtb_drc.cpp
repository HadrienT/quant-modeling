#include "quantModeling/risk/regulatory/frtb_drc.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace quantModeling::frtb
{
    namespace
    {
        [[noreturn]] void refuse(const DefaultExposure &x, const std::string &what)
        {
            throw InvalidInput("FRTB default risk, obligor '" + x.obligor + "': " + what);
        }

        bool is_equity(DefaultInstrument i)
        {
            return i == DefaultInstrument::Equity || i == DefaultInstrument::EquityDerivative;
        }

        /// A field must be given exactly when the instrument reads it.
        void check(const DefaultExposure &x, bool needed, Real field, const char *what)
        {
            if (needed && !std::isfinite(field))
                refuse(x, std::string("this instrument needs a finite ") + what);
            if (!needed && !std::isnan(field))
                refuse(x, std::string("this instrument has no ") + what);
        }

        void validate(const DefaultExposure &x)
        {
            using I = DefaultInstrument;
            if (x.obligor.empty())
                refuse(x, "an exposure needs the name of its obligor");
            if (!std::isfinite(x.value))
                refuse(x, "the value is not finite");
            const bool linear = x.instrument == I::Bond || x.instrument == I::Cds;
            check(x, linear, x.notional, "notional");
            check(x, !linear && x.instrument != I::Equity, x.value_at_zero, "value at zero recovery");
            check(x, x.instrument == I::DebtDerivative, x.value_at_recovery, "value at the recovery of the LGD");
            check(x, x.instrument != I::Equity, x.maturity,
                  x.instrument == I::Equity ? "maturity of its own: DefaultOptions has the choice" : "maturity");
            if (x.maturity < 0.0 || x.hedged_maturity < 0.0)
                refuse(x, "a maturity is negative");
            check(x, (x.instrument == I::Equity || x.instrument == I::Bond) && !std::isnan(x.hedged_maturity),
                  x.hedged_maturity,
                  "maturity of a hedged derivative");
            if (is_equity(x.instrument) != (x.seniority == Seniority::Equity) && x.instrument != I::Unlinked)
                refuse(x, "the seniority EQUITY goes with a share or an equity derivative, and only with them");
            if (x.instrument == I::Bond && x.value * x.notional < 0.0)
                refuse(x, "the value and the face of a bond have opposite signs");
            if (linear && x.notional == 0.0)
                refuse(x, "the notional is zero");
            // A price per 100 on a face in units would leave no loss at all.
            if (x.instrument == I::Bond && x.value != 0.0 && std::abs(x.value) < 1e-3 * std::abs(x.notional))
                refuse(x, "the value of the bond is under 0.1 % of its face: it must be an amount, not a price per 100");
            if (x.instrument == I::Cds && std::abs(x.value) > std::abs(x.notional))
                refuse(x, "a CDS cannot be worth more than its notional");
            if (x.zero_weight && x.quality == "DEFAULTED")
                refuse(x, "a defaulted obligor has no weight of 0 %");
        }

        /// The weight of a net jump-to-default (MAR22.24, MAR22.7; Art. 325y(1)
        /// and (2); US § .210(b)(3)(ii) and (iv)).
        Real risk_weight(const RuleSet &rules, const DefaultExposure &x)
        {
            const auto bucket = rules.default_risk.risk_weights.find(x.bucket);
            if (bucket == rules.default_risk.risk_weights.end())
                refuse(x, std::string("no bucket ") + name(x.bucket) + " in the rule set " + rules.name);
            const auto it = bucket->second.find(x.quality);
            if (it == bucket->second.end())
                refuse(x, "no credit quality '" + x.quality + "' in the bucket " + name(x.bucket) +
                              " of the rule set " + rules.name);
            if (x.bucket == DefaultBucket::PseGse && x.seniority == Seniority::Equity)
                refuse(x, "the bucket PSE_GSE is for debt; an equity goes to CORPORATE");
            if (x.zero_weight && rules.default_risk.zero_weight_for_sovereigns_only &&
                x.bucket != DefaultBucket::Sovereign)
                refuse(x, "the 0 % weight is for sovereigns only in the rule set " + rules.name);
            return x.zero_weight ? 0.0 : it->second;
        }

        /// The maturity that scales the exposure, before any floor.
        Time maturity(const DefaultExposure &x, const DefaultRules &rules, const DefaultOptions &options)
        {
            if (!std::isnan(x.hedged_maturity)) // a share or a bond: validate()
            {
                if (!(x.instrument == DefaultInstrument::Equity ? rules.shares_may_follow_hedged
                                                                : rules.bonds_may_follow_hedged))
                    refuse(x, "the text does not offer the maturity of the hedged derivative");
                return x.hedged_maturity;
            }
            if (x.instrument == DefaultInstrument::Equity)
                return options.shares_at_three_months ? rules.maturity_floor : 1.0;
            if (x.instrument == DefaultInstrument::EquityDerivative && options.equity_derivatives_at_three_months)
                return rules.maturity_floor; // Art. 495q(b), UK Art. 325x(4)
            return x.maturity;
        }

        /// Jumps of one obligor and one direction, by seniority, in absolute value.
        using Amounts = std::array<Real, seniority_count>;
    } // namespace

    const char *name(DefaultBucket bucket)
    {
        switch (bucket)
        {
            case DefaultBucket::Corporate:
                return "CORPORATE";
            case DefaultBucket::Sovereign:
                return "SOVEREIGN";
            case DefaultBucket::LocalGovernment:
                return "LOCAL_GOVERNMENT";
            case DefaultBucket::PseGse:
                return "PSE_GSE";
            case DefaultBucket::Defaulted:
                return "DEFAULTED";
        }
        throw InvalidInput("FRTB: unknown default risk bucket");
    }

    DefaultBucket default_bucket_from_name(const std::string &wanted)
    {
        for (DefaultBucket b : default_buckets)
            if (wanted == name(b))
                return b;
        if (wanted == "SECURITISATION" || wanted == "SECURITISATION_CTP")
            throw InvalidInput("FRTB: the default risk of securitisations (MAR22.27 to 22.45, Art. 325z to 325ad) is a "
                               "charge of its own, with the weights of the banking book's securitisation framework: "
                               "see frtb_securitisation.hpp; leaving it out understates the requirement");
        throw InvalidInput("FRTB: unknown default risk bucket '" + wanted +
                           "' (CORPORATE, SOVEREIGN, LOCAL_GOVERNMENT; in the US PSE_GSE and DEFAULTED)");
    }

    Real loss_given_default(const RuleSet &rules, Seniority seniority)
    {
        return rules.default_risk.loss_given_default[static_cast<std::size_t>(seniority)];
    }

    Real loss_given_default(const RuleSet &rules, const DefaultExposure &x)
    {
        const DefaultRules &r = rules.default_risk;
        Real loss = loss_given_default(rules, x.seniority);
        if (x.issuer != IssuerClass::Ordinary)
        {
            const auto it = r.issuer_loss_given_default.find(x.issuer);
            if (it == r.issuer_loss_given_default.end())
                refuse(x, "the rule set " + rules.name + " sets no issuer class apart");
            if (x.seniority != Seniority::Senior)
                refuse(x, "an issuer class goes with senior debt");
            if (x.bucket != DefaultBucket::PseGse && x.bucket != DefaultBucket::Defaulted)
                refuse(x, "an issuer class goes with the bucket PSE_GSE, or DEFAULTED");
            loss = it->second;
        }
        return x.quality == "DEFAULTED" ? r.defaulted_loss_given_default.value_or(loss) : loss;
    }

    Real gross_jump_to_default(const RuleSet &rules, const DefaultExposure &x)
    {
        validate(x);
        const Real lgd = loss_given_default(rules, x);
        Real direction = 0.0, jump = 0.0;
        switch (x.instrument)
        {
            case DefaultInstrument::Bond:
                // LGD N + P&L with P&L = value - N (MAR22.11, 22.14; Del. Reg. 2022/2257 Art. 1(1)).
                direction = x.notional;
                jump = lgd * x.notional + (x.value - x.notional);
                break;
            case DefaultInstrument::Cds:
                // MAR22.14, Table 1: the P&L is the mark-to-market.
                direction = x.notional;
                jump = lgd * x.notional + x.value;
                break;
            case DefaultInstrument::Equity:
                direction = jump = x.value; // MAR22.12(1); Art. 325w(5) and (6)
                break;
            case DefaultInstrument::EquityDerivative:
            case DefaultInstrument::Unlinked:
                // Notional 0, P&L = value, adjustment = -(value after the
                // loss): Del. Reg. 2022/2257 Art. 1(1) and (3), 3(2); Art. 2(1)
                // for the unlinked pay-offs, to which no LGD applies (MAR22.12(4)).
                direction = jump = x.value - x.value_at_zero;
                break;
            case DefaultInstrument::DebtDerivative:
                // Del. Reg. 2022/2257 Art. 1(2) and 3(1): the notional
                // (V_D - V_F) / (1 - LGD) turns LGD N + (V_A - N) - V_F into
                // V_A - V_D; it is 0 for non-senior debt, whose LGD is 1.
                // The same as the sold put and the bought call of MAR22.14.
                direction = x.value - x.value_at_zero;
                jump = lgd < 1.0 ? x.value - x.value_at_recovery : direction;
                break;
        }
        // MAR22.11, Art. 325w(1), (2), (5).
        return direction > 0.0 ? std::max(jump, 0.0) : std::min(jump, 0.0);
    }

    DefaultCharge default_charge(const RuleSet &rules, const std::vector<DefaultExposure> &exposures,
                                 const DefaultOptions &options)
    {
        const DefaultRules &r = rules.default_risk;
        if (options.equity_derivatives_at_three_months && !r.equity_derivatives_may_be_at_floor)
            throw InvalidInput("FRTB default risk: three months for equity derivatives is a choice of Art. 495q and of "
                               "the UK's Art. 325x(4), not of " +
                               rules.name);

        struct Jump
        {
            const DefaultExposure *exposure;
            Real amount; ///< Signed.
        };
        std::map<std::string, std::vector<Jump>> obligors;
        for (const DefaultExposure &x : exposures)
        {
            std::vector<Jump> &same = obligors[x.obligor];
            same.push_back({&x, gross_jump_to_default(rules, x)});
            // The shares and the subordinated debt of a GSE are not "GSE debt"
            // (US § .202): they go to the corporates and still net with it.
            const auto gse_or_corporate = [](DefaultBucket b)
            { return b == DefaultBucket::PseGse || b == DefaultBucket::Corporate; };
            const DefaultBucket first = same.front().exposure->bucket;
            if (first != x.bucket &&
                !(gse_or_corporate(first) && gse_or_corporate(x.bucket)))
                refuse(x, "one obligor belongs to one bucket");
        }

        struct Sums
        {
            Real net = 0.0, weighted = 0.0;
        };
        std::array<Sums, default_buckets.size()> longs, shorts;
        for (auto &[obligor, jumps] : obligors)
        {
            // Offsetting: the short has the same or a lower seniority
            // (MAR22.19(1), Art. 325x(1)).
            const auto offsets = [](const Jump &l, const Jump &s)
            { return l.amount > 0.0 && s.amount < 0.0 && s.exposure->seniority >= l.exposure->seniority; };

            Amounts long_left{}, short_left{};
            std::vector<Real> scaled(jumps.size());
            for (std::size_t i = 0; i < jumps.size(); ++i)
            {
                // MAR22.15 and 22.18: a floor of three months for all, and under
                // the CRR too, EBA Q&A 2024_7129. The other reading of
                // Art. 325x(2) and (3): only where nothing can offset.
                const bool floored = r.floor_when_offsetting ||
                                     std::none_of(jumps.begin(), jumps.end(), [&](const Jump &other)
                                                  { return offsets(jumps[i], other) || offsets(other, jumps[i]); });
                const Time t = maturity(*jumps[i].exposure, r, options);
                scaled[i] = jumps[i].amount * std::min(1.0, floored ? std::max(t, r.maturity_floor) : t);
                Amounts &side = scaled[i] > 0.0 ? long_left : short_left;
                side[static_cast<std::size_t>(jumps[i].exposure->seniority)] += std::abs(scaled[i]);
            }
            const Amounts long_gross = long_left, short_gross = short_left;
            // Each long takes the shorts of its own rank before those below it,
            // which more longs can use: the offset is the largest
            // possible. The least senior longs go first, so that a share short
            // offsets the share before the bond.
            for (std::size_t l = seniority_count; l-- > 0;)
                for (std::size_t s = l; s < seniority_count; ++s)
                {
                    const Real matched = std::min(long_left[l], short_left[s]);
                    long_left[l] -= matched;
                    short_left[s] -= matched;
                }
            // What is left of a rank is shared between its exposures, each at
            // its own weight.
            for (std::size_t i = 0; i < jumps.size(); ++i)
            {
                const DefaultExposure &x = *jumps[i].exposure;
                const Real weight = risk_weight(rules, x);
                if (scaled[i] == 0.0)
                    continue;
                const auto k = static_cast<std::size_t>(x.seniority);
                const bool is_long = scaled[i] > 0.0;
                const Real net = is_long ? scaled[i] * (long_left[k] / long_gross[k])
                                         : -scaled[i] * (short_left[k] / short_gross[k]);
                Sums &sums = (is_long ? longs : shorts)[static_cast<std::size_t>(x.bucket)];
                sums.net += net;
                sums.weighted += weight * net;
            }
        }

        DefaultCharge out;
        for (std::size_t b = 0; b < default_buckets.size(); ++b)
        {
            DefaultBucketCharge &c = out.buckets[b];
            c.net_long = longs[b].net;
            c.net_short = shorts[b].net;
            // MAR22.23, Art. 325y(4), WtS. An empty bucket has no ratio: 0.
            if (c.net_long > 0.0)
                c.hedge_benefit_ratio = c.net_long / (c.net_long + c.net_short);
            // MAR22.25, Art. 325y(4).
            c.requirement = std::max(longs[b].weighted - c.hedge_benefit_ratio * shorts[b].weighted, 0.0);
            out.requirement += c.requirement; // MAR22.26, Art. 325y(5)
        }
        if (!std::isfinite(out.requirement))
            throw InvalidInput("FRTB default risk: a charge is not finite: the amounts are too large");
        return out;
    }

} // namespace quantModeling::frtb
