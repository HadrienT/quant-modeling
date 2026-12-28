#include "quantModeling/risk/regulatory/frtb_sbm_rules.hpp"

#include <algorithm>

namespace quantModeling::frtb
{

    const char *name(RiskClass risk_class)
    {
        switch (risk_class)
        {
            case RiskClass::Girr:
                return "GIRR";
            case RiskClass::CsrNonSecuritisation:
                return "CSR_NON_SEC";
            case RiskClass::Equity:
                return "EQUITY";
            case RiskClass::Commodity:
                return "COMMODITY";
            case RiskClass::Fx:
                return "FX";
            case RiskClass::CsrSecuritisationNonCtp:
                return "CSR_SEC_NON_CTP";
            case RiskClass::CsrSecuritisationCtp:
                return "CSR_SEC_CTP";
        }
        throw InvalidInput("FRTB: unknown risk class");
    }

    RiskClass risk_class_from_name(const std::string &wanted)
    {
        for (RiskClass c : risk_classes)
            if (wanted == name(c))
                return c;
        if (wanted == "DRC")
            throw InvalidInput("FRTB: the default risk capital requirement (MAR22) is not part of the "
                               "sensitivities-based method: see default_charge (frtb_drc.hpp)");
        if (wanted == "RRAO")
            throw InvalidInput("FRTB: the residual risk add-on (MAR23) is not part of the sensitivities-based "
                               "method: see residual_risk_add_on (frtb_rrao.hpp)");
        throw InvalidInput("FRTB: unknown risk class '" + wanted +
                           "' (GIRR, CSR_NON_SEC, EQUITY, COMMODITY, FX, CSR_SEC_NON_CTP or CSR_SEC_CTP)");
    }

    const CsrRules &credit_rules(const RuleSet &rules, RiskClass risk_class)
    {
        switch (risk_class)
        {
            case RiskClass::CsrNonSecuritisation:
                return rules.csr;
            case RiskClass::CsrSecuritisationNonCtp:
                return rules.csr_non_ctp;
            case RiskClass::CsrSecuritisationCtp:
                return rules.csr_ctp;
            default:
                throw InvalidInput(std::string("FRTB: ") + name(risk_class) + " is not a credit spread class");
        }
    }

    namespace
    {
        constexpr auto IG = CreditQuality::InvestmentGrade;
        constexpr auto HY = CreditQuality::HighYieldOrNotRated;
        constexpr auto NoQuality = CreditQuality::None;

        /// A symmetric matrix with a unit diagonal from its strict upper
        /// triangle, in percent, row by row.
        std::vector<std::vector<Real>> symmetric(const std::vector<std::vector<Real>> &upper)
        {
            const std::size_t n = upper.size() + 1;
            std::vector<std::vector<Real>> m(n, std::vector<Real>(n, 1.0));
            for (std::size_t i = 0; i < upper.size(); ++i)
                for (std::size_t j = 0; j < upper[i].size(); ++j)
                    m[i][i + 1 + j] = m[i + 1 + j][i] = upper[i][j] / 100.0;
            return m;
        }

        /// Table 5 of MAR21.57, Table 5 of Art. 325aj of the CRR and of the UK,
        /// Table 4 of US § .209(b)(2)(iv)(B): the same figures.
        /// Rows: sovereigns; local government; financials; basic materials,
        /// energy, industrials; consumer; technology; health care, utilities;
        /// covered bonds; other sector; IG indices; HY indices.
        std::vector<std::vector<Real>> csr_sector_correlations()
        {
            return symmetric({
                {75, 10, 20, 25, 20, 15, 10, 0, 45, 45},
                {5, 15, 20, 15, 10, 10, 0, 45, 45},
                {5, 15, 20, 5, 20, 0, 45, 45},
                {20, 25, 5, 5, 0, 45, 45},
                {25, 5, 15, 0, 45, 45},
                {5, 20, 0, 45, 45},
                {5, 0, 45, 45},
                {0, 45, 45},
                {0, 0},
                {75},
            });
        }

        /// Corporates, sovereigns and local governments (MAR22.22; Art. 325y(3)
        /// of the CRR and of the UK), with one table of weights.
        std::map<DefaultBucket, std::map<std::string, Real>> in_three_buckets(
            const std::map<std::string, Real> &weights)
        {
            return {{DefaultBucket::Corporate, weights},
                    {DefaultBucket::Sovereign, weights},
                    {DefaultBucket::LocalGovernment, weights}};
        }

        /// The correlation trading portfolio keeps the buckets, sectors and
        /// correlations of the non-securitisations without the index buckets,
        /// under weights of its own, in the order of the buckets, and with one
        /// figure changed: 99.00 % between the bond and the CDS curves of a name.
        /// No bucket has a better weight for its best covered bonds.
        CsrRules correlation_trading(const CsrRules &non_securitisation, const std::vector<Real> &weights)
        {
            CsrRules r = non_securitisation;
            r.buckets.resize(weights.size());
            for (std::size_t i = 0; i < weights.size(); ++i)
                r.buckets[i].risk_weight = r.buckets[i].best_quality_risk_weight = weights[i];
            r.basis_correlation = 0.99;
            return r;
        }

        /// Tranches outside the correlation trading portfolio: eight sectors
        /// (RMBS prime, mid-prime, sub-prime; CMBS; asset-backed student loans,
        /// credit cards, auto; CLO outside the correlation trading portfolio),
        /// three qualities (senior investment grade 1 to 8, other investment
        /// grade 9 to 16, high yield and not rated 17 to 24) and 25, other sector.
        CsrRules tranches(const std::vector<Real> &weights)
        {
            CsrRules r;
            r.tenors = {0.5, 1.0, 3.0, 5.0, 10.0};
            for (std::size_t i = 0; i < weights.size(); ++i)
            {
                const bool other = i + 1 == weights.size();
                // Two tranches: 40 %. Every bucket is a sector of its own.
                r.buckets.push_back({std::to_string(i + 1), weights[i], weights[i], i, NoQuality, other ? 0.0 : 0.40, other});
            }
            r.sector_correlations.assign(weights.size(), std::vector<Real>(weights.size(), 0.0));
            for (std::size_t i = 0; i < weights.size(); ++i)
                r.sector_correlations[i][i] = 1.0;
            r.tenor_correlation = 0.80;
            r.basis_correlation = 0.999;
            r.rating_correlation = 1.0;
            return r;
        }

        /// The external ratings-based weights at one year, under the names each
        /// text gives to the grades: senior, junior, simple senior, simple
        /// junior. CRE42.4, Table 2, and CRE42.13, Table 4; Art. 263(3), Table 2,
        /// and 264(3), Table 4, of the CRR and of the UK: the same figures.
        std::map<std::string, std::array<Real, 4>> tranche_ratings(const std::vector<std::string> &names)
        {
            constexpr std::array<std::array<Real, 4>, 18> percent{{
                {15, 15, 10, 15},
                {15, 15, 10, 15},
                {25, 30, 15, 15},
                {30, 40, 15, 25},
                {40, 60, 20, 35},
                {50, 80, 30, 60},
                {60, 120, 35, 95},
                {75, 170, 45, 150},
                {90, 220, 55, 180},
                {120, 330, 70, 270},
                {140, 470, 120, 405},
                {160, 620, 135, 535},
                {200, 750, 170, 645},
                {250, 900, 225, 810},
                {310, 1050, 280, 945},
                {380, 1130, 340, 1015},
                {460, 1250, 415, 1250},
                {1250, 1250, 1250, 1250},
            }};
            std::map<std::string, std::array<Real, 4>> out;
            for (std::size_t i = 0; i < percent.size(); ++i)
                for (std::size_t j = 0; j < 4; ++j)
                    out[names.at(i)][j] = percent[i][j] / 100.0;
            return out;
        }

        RuleSet make_basel()
        {
            RuleSet r;
            r.name = "BASEL";

            r.girr.tenors = {0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 10.0, 15.0, 20.0, 30.0}; // MAR21.8(1)
            r.girr.risk_weights = {0.017, 0.017, 0.016, 0.013, 0.012,
                                   0.011, 0.011, 0.011, 0.011, 0.011}; // MAR21.42, Table 1
            r.girr.flat_risk_weight = 0.016;                           // MAR21.43
            // MAR21.44 and its footnote 12 (at the discretion of the bank: taken).
            r.girr.liquid_currencies = {"EUR", "USD", "GBP", "AUD", "JPY", "SEK", "CAD"};
            r.girr.theta = 0.03;            // MAR21.46, footnote 13
            r.girr.correlation_floor = 0.4; // the 40.0 % entries of Table 2
            r.girr.tenor_correlation_rounded_to_table = true;
            r.girr.curve_correlation = 0.999;    // MAR21.45, 21.47 and its FAQ1 (two inflation curves)
            r.girr.inflation_correlation = 0.40; // MAR21.48
            r.girr.basis_correlation = 0.0;      // MAR21.49
            r.girr.one_inflation_factor = false; // MAR21.47 FAQ1
            r.girr.cross_bucket = 0.50;          // MAR21.50

            r.csr.tenors = {0.5, 1.0, 3.0, 5.0, 10.0}; // MAR21.9(1)
            // Buckets: MAR21.51, Table 3. Weights: MAR21.53, Table 4; bucket 8,
            // footnote 17: 1.5 % for covered bonds rated AA- or higher. Names:
            // MAR21.54(1) and, for the indices, MAR21.55(1). Bucket 16: MAR21.56.
            r.csr.buckets = {
                {"1", 0.005, 0.005, 0, IG, 0.35},
                {"2", 0.010, 0.010, 1, IG, 0.35},
                {"3", 0.050, 0.050, 2, IG, 0.35},
                {"4", 0.030, 0.030, 3, IG, 0.35},
                {"5", 0.030, 0.030, 4, IG, 0.35},
                {"6", 0.020, 0.020, 5, IG, 0.35},
                {"7", 0.015, 0.015, 6, IG, 0.35},
                {"8", 0.025, 0.015, 7, IG, 0.35},
                {"9", 0.020, 0.020, 0, HY, 0.35},
                {"10", 0.040, 0.040, 1, HY, 0.35},
                {"11", 0.120, 0.120, 2, HY, 0.35},
                {"12", 0.070, 0.070, 3, HY, 0.35},
                {"13", 0.085, 0.085, 4, HY, 0.35},
                {"14", 0.055, 0.055, 5, HY, 0.35},
                {"15", 0.050, 0.050, 6, HY, 0.35},
                {"16", 0.120, 0.120, 8, NoQuality, 0.0, true},
                // MAR21.57(1): the rating factor is for buckets 1 to 15 only.
                {"17", 0.015, 0.015, 9, NoQuality, 0.80},
                {"18", 0.050, 0.050, 10, NoQuality, 0.80},
            };
            r.csr.sector_correlations = csr_sector_correlations(); // MAR21.57, Table 5
            r.csr.tenor_correlation = 0.65;                        // MAR21.54(2), 21.55(2)
            r.csr.basis_correlation = 0.999;                       // MAR21.54(3), 21.55(3)
            r.csr.rating_correlation = 0.50;                       // MAR21.57(1)

            // Securitisations, correlation trading portfolio. Buckets: MAR21.58.
            // Weights: MAR21.59, Table 6. MAR21.60: the correlations of MAR21.54
            // and 21.55 but 99.00 % for the basis; MAR21.61: those of MAR21.57.
            r.csr_ctp = correlation_trading(r.csr, {0.04, 0.04, 0.08, 0.05, 0.04, 0.03, 0.02, 0.06, 0.13, 0.13, 0.16, 0.10, 0.12, 0.12, 0.12, 0.13});
            // The others. Buckets: MAR21.62, Table 7. Weights: MAR21.64, Table 8,
            // for 1 to 8; MAR21.65, times 1.25 for 9 to 16; MAR21.66, times 1.75
            // for 17 to 24; MAR21.67, 3.5 % for 25. MAR21.68: tranche 40 %, tenor
            // 80 %, basis 99.90 %; MAR21.69, the sum of the absolute values in 25;
            // MAR21.70: 0 % between buckets; MAR21.71: 25 is added to the others.
            r.csr_non_ctp = tranches({0.009, 0.015, 0.020, 0.020, 0.008, 0.012, 0.012, 0.014,
                                      0.009 * 1.25, 0.015 * 1.25, 0.020 * 1.25, 0.020 * 1.25,
                                      0.008 * 1.25, 0.012 * 1.25, 0.012 * 1.25, 0.014 * 1.25,
                                      0.009 * 1.75, 0.015 * 1.75, 0.020 * 1.75, 0.020 * 1.75,
                                      0.008 * 1.75, 0.012 * 1.75, 0.012 * 1.75, 0.014 * 1.75,
                                      0.035});
            r.csr_non_ctp.other_sector_added = true;

            // Weights: MAR21.77, Table 10. Vega: MAR21.92, Table 13 and FAQ1.
            // Names: MAR21.78(2). Bucket 11: MAR21.79.
            r.equity.buckets = {
                {"1", 0.55, 0.0055, 0.7778, 0.15},
                {"2", 0.60, 0.0060, 0.7778, 0.15},
                {"3", 0.45, 0.0045, 0.7778, 0.15},
                {"4", 0.55, 0.0055, 0.7778, 0.15},
                {"5", 0.30, 0.0030, 0.7778, 0.25},
                {"6", 0.35, 0.0035, 0.7778, 0.25},
                {"7", 0.40, 0.0040, 0.7778, 0.25},
                {"8", 0.50, 0.0050, 0.7778, 0.25},
                {"9", 0.70, 0.0070, 1.0, 0.075},
                {"10", 0.50, 0.0050, 1.0, 0.125},
                {"11", 0.70, 0.0070, 1.0, 0.0, false, true},
                {"12", 0.15, 0.0015, 0.7778, 0.80, true},
                {"13", 0.25, 0.0025, 0.7778, 0.80, true},
            };
            r.equity.spot_repo_correlation = 0.999; // MAR21.78(1) and (4)
            r.equity.cross_bucket = 0.15;           // MAR21.80(1)
            r.equity.cross_index_buckets = 0.75;    // MAR21.80(3)
            r.equity.cross_index_and_sector = 0.45; // MAR21.80(4)

            r.commodity.tenors = {0.0, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 10.0, 15.0, 20.0, 30.0}; // MAR21.13(1)(b)
            // Weights: MAR21.82, Table 11. Names: MAR21.83(1), Table 12.
            // Tenors: MAR21.83(2). Bucket 11: MAR21.85(2).
            r.commodity.buckets = {
                {"1", 0.30, 0.55, 0.99},
                {"2", 0.35, 0.95, 0.99},
                {"3", 0.60, 0.40, 0.99},
                {"4", 0.80, 0.80, 0.99},
                {"5", 0.40, 0.60, 0.99},
                {"6", 0.45, 0.65, 0.99},
                {"7", 0.20, 0.55, 0.99},
                {"8", 0.35, 0.45, 0.99},
                {"9", 0.25, 0.15, 0.99},
                {"10", 0.35, 0.40, 0.99},
                {"11", 0.50, 0.15, 0.99, true},
            };
            r.commodity.location_correlation = 0.999; // MAR21.83(3)
            r.commodity.cross_bucket = 0.20;          // MAR21.85(1)

            r.fx.risk_weight = 0.15; // MAR21.87
            // MAR21.88 and its footnotes 22 (each against USD) and 23 (their
            // first-order crosses): any pair of these (at the discretion of the
            // bank: taken).
            r.fx.liquid_currencies = {"USD", "EUR", "JPY", "GBP", "AUD", "CAD", "CHF", "MXN", "CNY", "NZD",
                                      "RUB", "HKD", "SGD", "TRY", "KRW", "SEK", "ZAR", "INR", "NOK", "BRL"};
            r.fx.cross_bucket = 0.60;    // MAR21.89
            r.fx.curvature_scalar = 1.5; // MAR21.98

            r.vega.tenors = {0.5, 1.0, 3.0, 5.0, 10.0}; // MAR21.8(4), 21.9(2), 21.12(2), 21.13(2), 21.14(2)
            r.vega.alpha = 0.01;                        // MAR21.93(1)(a) and (2)(a)
            r.vega.risk_weight = 1.0;                   // MAR21.92, Table 13

            // Default risk. MAR22.12, by seniority; MAR22.24, Table 2.
            r.default_risk.loss_given_default = {0.25, 0.75, 1.00, 1.00};
            r.default_risk.risk_weights = in_three_buckets({{"AAA", 0.005}, {"AA", 0.02}, {"A", 0.03}, {"BBB", 0.06}, {"BB", 0.15}, {"B", 0.30}, {"CCC", 0.50}, {"UNRATED", 0.15}, {"DEFAULTED", 1.00}});
            r.default_risk.maturity_floor = 0.25; // MAR22.18
            r.default_risk.floor_when_offsetting = true;

            // Residual risks. MAR23.8(2) and (3); MAR23.7.
            r.residual_risk.exotic_weight = 0.01;
            r.residual_risk.other_weight = 0.001;
            r.residual_risk.listing_exempts_exotic = false;

            // Tranches in the banking book, at one year (MAR22.34(1)).
            SecuritisationRules &s = r.securitisation;
            s.sa_p = 1.0;                       // CRE41.12
            s.sa_simple_p = 0.5;                // CRE41.21
            s.sa_resecuritisation_p = 1.5;      // CRE41.16(3)
            s.unknown_delinquency_limit = 0.05; // CRE41.9, 41.10
            s.floor = 0.15;                     // CRE41.15, 42.7, 44.26
            s.simple_senior_floor = 0.10;       // CRE41.22, 42.14, 44.29
            s.resecuritisation_floor = 1.00;    // CRE41.18
            // CRE44.17, Table 1 and the floor of p; CRE44.28 for the simple ones.
            s.p_coefficients = {
                {0.0, 3.56, -1.85, 0.55, 0.07},
                {0.11, 2.61, -2.91, 0.68, 0.07},
                {0.16, 2.87, -1.03, 0.21, 0.07},
                {0.22, 2.35, -2.46, 0.48, 0.07},
                {0.0, 0.0, -7.48, 0.71, 0.24},
                {0.0, 0.0, -5.78, 0.55, 0.27},
            };
            s.irba_p_floor = 0.3;
            s.granular_from = 25.0;
            s.ratings = tranche_ratings({"AAA", "AA+", "AA", "AA-", "A+", "A", "A-", "BBB+", "BBB", "BBB-", "BB+", "BB", "BB-", "B+", "B", "B-", "CCC", "BELOW_CCC"});
            // CRE42.2, Table 1; CRE42.12, Table 3.
            s.short_ratings = {{"A-1", {0.15, 0.10}}, {"A-2", {0.50, 0.30}}, {"A-3", {1.00, 0.60}}, {"OTHER", {12.50, 12.50}}};
            s.senior_cap_floor = 0.0; // CRE40.50, 40.51

            // Indices. MAR21.31(2) to (5); MAR21.33(1) and (2). MAR21.34, FAQ1
            // for the correlation trading portfolio: "at least, 75 %".
            LookThroughRules &l = r.look_through;
            l.minimum_constituents = 20;
            l.largest_constituent = 0.25;
            l.largest_tenth = 0.60; // "less than"
            l.minimum_capitalisation = 40e9;
            l.capitalisation_currency = "USD";
            l.ctp_sector_share_inclusive = true;
            l.equity_index_buckets[0] = "12";
            l.equity_index_buckets[1] = "13";
            l.credit_index_buckets[0] = "17";
            l.credit_index_buckets[1] = "18";
            // Funds. MAR21.35, 21.36: the fund as a whole; (2)(a), 1 %.
            // MAR21.36(3) and 22.8: an unrated share, neither offset nor
            // diversified, at the weight its mandate allows.
            l.fund_visible_share = 1.0;
            l.tracking_difference = 0.01;
            l.fund_quality = "UNRATED";
            l.fund_default_apart = true;
            l.fund_weight_from_mandate = true;
            return r;
        }

        RuleSet make_eu()
        {
            // Every section is set again from the CRR's own articles; what is
            // inherited is what the comment says is the same figure.
            RuleSet r = make_basel();
            r.name = "EU";

            // GIRR. Tenors: Art. 325l(1). Weights: Art. 325ae(1), Table 3, and
            // (2): the figures of MAR21.42 and 21.43. Division by sqrt(2):
            // Art. 325ae(3), mandatory, for the currencies of Delegated
            // Regulation (EU) 2022/2058, Annex I (the seven of MAR21.44) and
            // the domestic one. Art. 325af(1), (3): 99.90 %; (4): 40 %;
            // (5): 0 %. Art. 325ag(1): 50 %.
            r.girr.tenor_correlation_rounded_to_table = false; // Art. 325af(2): the formula
            r.girr.one_inflation_factor = true;                // Art. 325l(5)

            // CSR. Art. 325ah(1), Table 4. Art. 325ai(1): 35 % in buckets 1 to
            // 18, 80 % otherwise. Art. 325aj: the rating factor, point (a):
            // bucket 1 counts as credit quality steps 1 to 3; (b) none with
            // bucket 18; (c) and (d): it applies to the indices too, unlike
            // MAR21.57(1), bucket 19 going with steps 1 to 3 and bucket 20 with
            // steps 4 to 6. Bucket 9 has no credit quality in Table 4; it is
            // read as steps 1 to 3 since bucket 13 takes the covered bonds of
            // steps 4 to 6. Bucket 10: 1.5 % in step 1, 2.5 % in steps 2 and 3.
            r.csr.buckets = {
                {"1", 0.005, 0.005, 0, IG, 0.35},
                {"2", 0.005, 0.005, 0, IG, 0.35},
                {"3", 0.010, 0.010, 1, IG, 0.35},
                {"4", 0.050, 0.050, 2, IG, 0.35},
                {"5", 0.030, 0.030, 3, IG, 0.35},
                {"6", 0.030, 0.030, 4, IG, 0.35},
                {"7", 0.020, 0.020, 5, IG, 0.35},
                {"8", 0.015, 0.015, 6, IG, 0.35},
                {"9", 0.010, 0.010, 7, IG, 0.35},
                {"10", 0.025, 0.015, 7, IG, 0.35},
                {"11", 0.020, 0.020, 0, HY, 0.35},
                {"12", 0.040, 0.040, 1, HY, 0.35},
                {"13", 0.120, 0.120, 2, HY, 0.35},
                {"14", 0.070, 0.070, 3, HY, 0.35},
                {"15", 0.085, 0.085, 4, HY, 0.35},
                {"16", 0.055, 0.055, 5, HY, 0.35},
                {"17", 0.050, 0.050, 6, HY, 0.35},
                {"18", 0.120, 0.120, 8, NoQuality, 0.0, true}, // Art. 325ai(2)
                {"19", 0.015, 0.015, 9, IG, 0.80},
                {"20", 0.050, 0.050, 10, HY, 0.80},
            };
            // Correlation trading portfolio: Art. 325ak, Table 6; Art. 325al, the
            // correlations of 325ai and 325aj but 99.00 % for the basis.
            r.csr_ctp = correlation_trading(r.csr, {0.04, 0.04, 0.04, 0.08, 0.05, 0.04, 0.03, 0.02, 0.03, 0.06, 0.13, 0.13, 0.16, 0.10, 0.12, 0.12, 0.12, 0.13});
            // Other tranches: Art. 325am(1), Table 7; 325an(1), (2); 325ao:
            // the figures of MAR21.64 to 21.71.

            // Equity: Art. 325ap(1), Table 8; 325aq(1), (2), (4); 325ar;
            // 325ax(2), Table 1: the figures of MAR21.77 to 21.80 and 21.92.

            // Commodity: Art. 325as, Table 9, splits carbon trading out of
            // bucket 3. Table 10 of Art. 325at(3) has no row for 3a and 3b;
            // its row 3 is still "electricity and carbon trading": 40 %.
            // Art. 325p(2) lists no zero maturity, but Annex X of the EBA's
            // benchmarking standards does (CM_D_0.00): it is accepted.
            r.commodity.buckets.insert(r.commodity.buckets.begin() + 3,
                                       {{"3a", 0.40, 0.40, 0.99}, {"3b", 0.60, 0.40, 0.99}});

            // FX: Art. 325av(1), 15 %; (4) with Annex II of Delegated
            // Regulation (EU) 2022/2058: every pair of the twenty currencies of
            // MAR21.88 and these twelve; Art. 325aw, 60 %; Art. 325q(5), 1.5.
            for (const char *a : {"USD", "JPY", "GBP", "CHF"})
                for (const char *b : {"DKK", "BGN", "HRK"})
                    r.fx.liquid_pairs.insert(std::minmax(std::string(a), std::string(b)));

            // Vega: Art. 325l(7), 325ax(2), 325ay(1): the figures of MAR21.92, 21.93.

            // Art. 325av(2) and (3): 15 % / 3 with the standard band, the band
            // itself when narrower. Art. 325ag(2): 80 %. The Danish krone is the
            // one currency left in the mechanism, with a band of 2.25 % (ECB,
            // Economic Bulletin 8/2020, "The European exchange rate mechanism
            // (ERM II) as a preparatory phase on the path towards euro
            // adoption", chart 1, note 6; Bulgaria joined the euro area on
            // 2026-01-01).
            r.erm2.bands = {{"DKK", 0.0225}};
            r.erm2.standard_risk_weight = 0.15 / 3.0;
            r.erm2.cross_bucket = 0.80;

            // Default risk. Art. 325w(3) and (6): the figures of MAR22.12.
            // Art. 325y(1), Table 2.
            r.default_risk.risk_weights = in_three_buckets({{"CQS1", 0.005}, {"CQS2", 0.03}, {"CQS3", 0.06}, {"CQS4", 0.15}, {"CQS5", 0.30}, {"CQS6", 0.50}, {"UNRATED", 0.15}, {"DEFAULTED", 1.00}});
            r.default_risk.floor_when_offsetting = true; // Art. 325x(3) with EBA Q&A 2024_7129

            // Residual risks. Art. 325u(3): the figures of MAR23.8; (4)(a), (b).
            r.residual_risk.listing_exempts_exotic = true;

            // Tranches: Art. 325aa(1), (2). Art. 261(1), p = 1 and 15 %; (2),
            // 5 %; 262, 0.5 and 10 %; 269(1), 1.5 and 100 %; 259(1), 260; 263,
            // 264; 267(1), (4): the figures of CRE40 to CRE44.
            const std::vector<std::string> steps = []
            {
                std::vector<std::string> names;
                for (int k = 1; k <= 17; ++k)
                    names.push_back("CQS" + std::to_string(k));
                names.push_back("OTHER");
                return names;
            }();
            r.securitisation.ratings = tranche_ratings(steps);
            // Art. 263(2), Table 1; 264(2), Table 3.
            r.securitisation.short_ratings = {{"CQS1", {0.15, 0.10}}, {"CQS2", {0.50, 0.30}}, {"CQS3", {1.00, 0.60}}, {"OTHER", {12.50, 12.50}}};

            // Indices. Art. 325i(3)(b) to (e); (1)(c), (2): more than 75 %, for
            // an index of the correlation trading portfolio too.
            r.look_through.largest_tenth_inclusive = true; // (d): "no more than 60 %"
            r.look_through.capitalisation_currency = "EUR";
            r.look_through.ctp_sector_share_inclusive = false;
            // Art. 325ah(1), Table 4: "a majority of its individual constituents",
            // read by weight (WP 37 §14, reading 6).
            r.look_through.credit_quality_share = 0.5;
            r.look_through.credit_quality_inclusive = false;
            r.look_through.credit_index_buckets[0] = "19";
            r.look_through.credit_index_buckets[1] = "20";
            // Funds. Art. 325j(1)(a) with 104(8)(a); (2), 1 %; (1a)(a), unrated;
            // (1a)(b), each fund a portfolio of its own.
            r.look_through.fund_sensitivities_apart = true;
            r.look_through.fund_weight_from_mandate = false;
            return r;
        }

        RuleSet make_eu_relief()
        {
            RuleSet r = make_eu();
            r.name = "EU_RELIEF";
            r.multiplier = 0.9;                                       // Art. 495s(1)
            r.default_risk.shares_may_follow_hedged = true;           // Art. 495q(a)
            r.default_risk.equity_derivatives_may_be_at_floor = true; // Art. 495q(b)
            r.residual_risk.temporary_relief = true;                  // Art. 495p
            r.look_through.fund_visible_share = 0.5;                  // Art. 495o(1)(a)
            r.look_through.fund_partial_is_choice = true;             // Art. 495o(1): "may"
            r.look_through.ctp_may_look_through = true;               // Art. 495t
            r.applies_from = "2027-01-01";
            r.applies_to = "2029-12-31";
            // Art. 495r: the tenor correlation divided by 99.1 % for EU ETS
            // carbon (bucket 3a); between equal tenors it stays 1.
            for (CommodityBucket &b : r.commodity.buckets)
                if (b.id == "3a")
                    b.tenor_correlation = 0.99 / 0.991;
            return r;
        }

        RuleSet make_uk()
        {
            // PRA2026/1, Market Risk: Advanced Standardised Approach (CRR) Part,
            // unless said otherwise. Every section was read against the text;
            // what is inherited is what the comment says is the same figure as
            // in Basel.
            RuleSet r = make_basel();
            r.name = "UK";
            r.applies_from = "2027-01-01";

            // GIRR. Tenors: Art. 325l(1). Weights: Art. 325ae(1), Table 3;
            // (2), 1.6 %. Division by sqrt(2): Art. 325ae(3), mandatory, for the
            // domestic currency and the seven of Internal Model Approach (CRR)
            // Part, Art. 325bd(8)(a). Art. 325af(1), (3): 99.90 %; (4): 40 %;
            // (5): 0 %; (6): 99.90 % between two inflation curves, each a factor
            // by Art. 325l(5). Art. 325ag(1): 50 %; (2), left blank: no ERM II.
            r.girr.tenor_correlation_rounded_to_table = false; // Art. 325af(2): the formula

            // CSR. Tenors: Art. 325m(1). Art. 325ah(1), Table 4: the numbers and
            // weights of Basel's Table 4; bucket 1 also holds the UK government
            // and the Bank of England whatever their rating; bucket 8, 1.5 %
            // when rated AA- or higher. Art. 325ai(1): 35 % in buckets 1 to 15,
            // 80 % in 17 and 18; tenors 65 %; curves 99.90 %; (2): bucket 16.
            // Art. 325aj: Table 5, and 50 % unless both buckets are of one
            // rating category, with no limit to buckets 1 to 15, unlike
            // MAR21.57(1): 17 and 18 are read with the quality that defines them
            // (WP 37 §12, reading 1).
            for (CsrBucket &b : r.csr.buckets)
                if (b.id == "17")
                    b.quality = IG;
                else if (b.id == "18")
                    b.quality = HY;
            // Securitisations: Art. 325ak, Table 6, and 325al; 325am, Table 7,
            // 325an and 325ao: the figures of MAR21.58 to 21.71.

            // Equity: Art. 325ap(1), Table 8; 325aq(1) to (5); 325ar; 325ax(2),
            // Table 11: the figures of MAR21.77 to 21.80 and 21.92.

            // Commodity. Tenors, zero included: Art. 325p(2). Art. 325as,
            // Table 9, and 325at(3), Table 10, split Basel's bucket 3 in two:
            // electricity and carbon trading. Art. 325at(2) for 3b and (2A)
            // for the others: 99 % and 99.90 %. Art. 325au: 20 %, 0 % with bucket 11.
            const auto third = std::find_if(r.commodity.buckets.begin(), r.commodity.buckets.end(),
                                            [](const CommodityBucket &b)
                                            { return b.id == "3"; });
            *third = {"3a", 0.60, 0.40, 0.99};
            r.commodity.buckets.insert(third + 1, {"3b", 0.60, 0.40, 0.99});

            // FX: Art. 325av(1), 15 %; (4), mandatory, any pair of the twenty
            // currencies of Internal Model Approach (CRR) Part, Art. 325bd(8)(b):
            // those of MAR21.88; (2) and (3), left blank. Art. 325aw, 60 %;
            // Art. 325q(5), 1.5.

            // Vega: Art. 325l(7), 325m(2), 325o(3), 325p(3), 325q(2); 325ax(2);
            // 325ay(1), 1 %: the figures of MAR21.92 and 21.93.

            // Default risk. Art. 325w(3), (4): the losses of MAR22.12. Art. 325y(1),
            // Table 2: the ratings and weights of MAR22.24. Art. 325x(2)(b) and
            // (3): the floor of three months, whether positions offset or not.
            r.default_risk.equity_derivatives_may_be_at_floor = true; // Art. 325x(4)

            // Residual risks. Art. 325u(3): the figures of MAR23.8; (4): listing
            // and clearing exempt the other residual risks only; (4a): both legs
            // of an exact match; (5)(d): a future realised volatility is exotic.

            // Tranches: Art. 325aa(1), (2). Securitisation (CRR) Part, Art. 259
            // to 264, 267 and 269, as of 1 January 2027: the figures of CRE40 to
            // CRE44 and a choice, p by the formula of the internal
            // ratings-based approach, Art. 261(1) and 262.
            r.securitisation.sa_formula_bounds = {0.5, 1.0};
            r.securitisation.sa_simple_formula_bounds = {0.3, 0.5};
            r.securitisation.ratings = eu_crr().securitisation.ratings;
            r.securitisation.short_ratings = eu_crr().securitisation.short_ratings;
            // Art. 325ad(3) prints a floor of 0 on each bucket.
            r.securitisation.ctp_bucket_floored = true;

            // Indices. Art. 325i(3)(b) to (e): GBP 32 billion; (1)(c), (2).
            r.look_through.largest_tenth_inclusive = true;
            r.look_through.credit_quality_share = 0.5; // Art. 325ah(1), Table 4, as in the CRR
            r.look_through.credit_quality_inclusive = false;
            r.look_through.minimum_capitalisation = 32e9;
            r.look_through.capitalisation_currency = "GBP";
            r.look_through.ctp_sector_share_inclusive = false;
            // Funds. Art. 325j(1)(a), half of the value; (1)(b)(iii), the weight
            // of a third party; (1A), unrated; (2), 1 %.
            r.look_through.fund_visible_share = 0.5;
            r.look_through.fund_third_party_weight = true;
            r.look_through.fund_default_apart = false;
            r.look_through.fund_weight_from_mandate = false;
            return r;
        }

        RuleSet make_us()
        {
            // Common rule of the final rule of 10 December 2026. The divisions by
            // sqrt(2) are at the bank's discretion ("may"): taken, as for Basel.
            RuleSet r = make_basel();
            r.name = "US";
            r.applies_from = "2028-01-01";

            // GIRR. Tenors: § .208(b)(1)(i)(B). § .209(b)(1)(ii), Table 1; (iii),
            // 1.6 %; (iv): the seven currencies of MAR21.44. (v)(A), (C), (D):
            // 99.9 % between curves, inflation curves included; (B), Table 2:
            // the figures of MAR21.46, rounded as there; (E): 40 %; (F): 0 %.
            // (vi): 50 %.
            r.girr.reporting_currency_is_liquid = false; // (iv) names it nowhere
            // § .208(b)(3): curvature by curve. § .209(d)(3)(i): 99.8 %, as
            // printed (the square of 99.9 % is 99.8001 %).
            r.girr.curvature_curve_correlation = 0.998;

            // CSR. Tenors: § .208(c)(1)(ii). § .209(b)(2)(ii), Table 3: 9 to 15
            // speculative grade, 16 the covered bonds under investment grade, 17
            // the sovereigns under speculative grade. (iii)(A), (C): 35 %, 80 %
            // for the indices; 65 %; 99.9 %; (B): bucket 18. (iv)(A): 50 %
            // within buckets 1 to 17 only, speculative and sub-speculative grade
            // being one category; (B), Table 4: the figures of MAR21.57. The
            // cross-reference of (c)(3)(ii)(B) and (d)(3)(ii) for vega and
            // curvature is to the 35 % alone; the indices keep their 80 %
            // (WP 37 §12, reading 4).
            r.csr.buckets = {
                {"1", 0.005, 0.005, 0, IG, 0.35},
                {"2", 0.010, 0.010, 1, IG, 0.35},
                {"3", 0.050, 0.050, 2, IG, 0.35},
                {"4", 0.030, 0.030, 3, IG, 0.35},
                {"5", 0.030, 0.030, 4, IG, 0.35},
                {"6", 0.020, 0.020, 5, IG, 0.35},
                {"7", 0.015, 0.015, 6, IG, 0.35},
                {"8", 0.015, 0.015, 7, IG, 0.35},
                {"9", 0.030, 0.030, 0, HY, 0.35},
                {"10", 0.040, 0.040, 1, HY, 0.35},
                {"11", 0.120, 0.120, 2, HY, 0.35},
                {"12", 0.070, 0.070, 3, HY, 0.35},
                {"13", 0.085, 0.085, 4, HY, 0.35},
                {"14", 0.055, 0.055, 5, HY, 0.35},
                {"15", 0.050, 0.050, 6, HY, 0.35},
                {"16", 0.025, 0.025, 7, HY, 0.35},
                {"17", 0.070, 0.070, 0, HY, 0.35},
                {"18", 0.120, 0.120, 8, NoQuality, 0.0, true},
                {"19", 0.015, 0.015, 9, NoQuality, 0.80},
                {"20", 0.050, 0.050, 10, NoQuality, 0.80},
            };

            // Correlation trading portfolio. § .209(b)(3)(ii), Table 5: 1 to 7
            // investment grade, 8 to 14 speculative grade, 15 sub-speculative
            // sovereigns, 16 other; no covered bonds. (iii), 99.0 % for the
            // basis; (iii)(C), Table 6: the figures of MAR21.57, the two lower grades
            // being one category.
            r.csr_ctp = r.csr;
            r.csr_ctp.basis_correlation = 0.99;
            r.csr_ctp.buckets = {
                {"1", 0.04, 0.04, 0, IG, 0.35},
                {"2", 0.04, 0.04, 1, IG, 0.35},
                {"3", 0.08, 0.08, 2, IG, 0.35},
                {"4", 0.05, 0.05, 3, IG, 0.35},
                {"5", 0.04, 0.04, 4, IG, 0.35},
                {"6", 0.03, 0.03, 5, IG, 0.35},
                {"7", 0.02, 0.02, 6, IG, 0.35},
                {"8", 0.13, 0.13, 0, HY, 0.35},
                {"9", 0.13, 0.13, 1, HY, 0.35},
                {"10", 0.16, 0.16, 2, HY, 0.35},
                {"11", 0.10, 0.10, 3, HY, 0.35},
                {"12", 0.12, 0.12, 4, HY, 0.35},
                {"13", 0.12, 0.12, 5, HY, 0.35},
                {"14", 0.12, 0.12, 6, HY, 0.35},
                {"15", 0.16, 0.16, 0, HY, 0.35},
                {"16", 0.13, 0.13, 8, NoQuality, 0.0, true},
            };
            // Other tranches. § .209(b)(4)(ii), Table 7, whose weights are
            // printed to two decimals; (iii): the figures of MAR21.68 and 21.69;
            // (iv): 0 % between any two buckets, 25 included, which is not added.
            r.csr_non_ctp = tranches({0.0090, 0.0150, 0.0200, 0.0200, 0.0080, 0.0120, 0.0120, 0.0140,
                                      0.0113, 0.0188, 0.0250, 0.0250, 0.0100, 0.0150, 0.0150, 0.0175,
                                      0.0158, 0.0263, 0.0350, 0.0350, 0.0140, 0.0210, 0.0210, 0.0245,
                                      0.0350});

            // Equity: § .209(b)(5)(ii), Table 8; (iii); (iv); (c)(2), Table 11:
            // the figures of MAR21.77 to 21.80 and 21.92.

            // Commodity. Tenors: § .208(g)(1)(ii). § .209(b)(6)(ii), Table 9, and
            // (iii)(A)(1), Table 10: bucket 3 is carbon alone, electricity is
            // in bucket 6 with gas, bucket 12 is for indices. (iii)(A)(2),
            // 99 %; (3), 99.9 %. (iv): 20 % within 1 to 10 and 12, 0 % with 11.
            r.commodity.buckets.push_back({"12", 0.30, 0.50, 0.99});

            // FX: § .209(b)(7)(ii), 15 %, and the currencies of MAR21.88 without
            // the rouble; (iii), 60 %; (d)(2)(i)(A) and (B), 1.5.
            r.fx.liquid_currencies.erase("RUB");

            // Vega. § .208(b)(2), (c)(2), (f)(2), (g)(2), (h)(2); § .209(c)(2),
            // Table 11; (c)(3)(i), 1 %. (c)(3)(ii)(A) applies the delta
            // correlation to the vegas of inflation and of the basis.
            r.vega.girr_delta_correlation_prescribed = true;

            // Default risk. § .210(b)(1)(iv)(A), (B), (C), (F): 100 % for equity
            // and non-senior debt, 75 % for senior debt, that of a GSE that no
            // GSE guarantees included, 25 % for covered bonds; (A): 100 % for a
            // defaulted position; (D) and (E).
            r.default_risk.defaulted_loss_given_default = 1.00;
            r.default_risk.issuer_loss_given_default = {{IssuerClass::UsPse, 0.50}, {IssuerClass::GseGuaranteed, 0.25}};
            // § .210(b)(3)(i) and (ii), Table 1.
            const auto weights = [](Real investment_grade)
            {
                return std::map<std::string, Real>{
                    {"INVESTMENT_GRADE", investment_grade}, {"SPECULATIVE", 0.22}, {"SUB_SPECULATIVE", 0.50}};
            };
            r.default_risk.risk_weights = {{DefaultBucket::Sovereign, weights(0.006)},
                                           {DefaultBucket::PseGse, weights(0.021)},
                                           {DefaultBucket::Corporate, weights(0.041)},
                                           {DefaultBucket::Defaulted, {{"DEFAULTED", 1.00}}}};
            r.default_risk.zero_weight_for_sovereigns_only = true; // § .210(b)(3)(iv)
            // § .210(a)(2)(iii)(A): the floor of three months; (A)(1) and (2).
            r.default_risk.shares_may_follow_hedged = true;
            r.default_risk.bonds_may_follow_hedged = true;

            // Residual risks. § .211(c)(1): 1.0 % and 0.1 %; (b)(1)(i) and (ii):
            // listing and clearing exempt the other residual risks only; (iii).
            r.residual_risk.simple_options_exempt = true;

            // Tranches, expanded risk-weighted assets: § .210(c)(3)(iii)(C)(1)
            // with § .133 only, the one approach there is, 1250 % without it
            // (§ .132(a)(3)). § .133(a)(4), 20 % and 100 %; (a)(5), p of 0.5 and
            // 1.5; (b), no rule for an unknown delinquency status. § .132(k): the
            // cap, not under 20 %.
            SecuritisationRules &s = r.securitisation;
            s = {};
            s.sa_p = 0.5;
            s.sa_resecuritisation_p = 1.5;
            s.resecuritisation_delinquency = true; // (b)(1)
            s.floor = 0.20;
            s.resecuritisation_floor = 1.00;
            s.senior_cap_floor = 0.20;
            s.ctp_loss_given_default = true; // § .210(d)(3)(iv)(D)(2)

            // Indices. § .205(d)(1)(i): a choice, "at least 75 percent", for a
            // correlation trading position too (§ .202, "Look-through approach").
            // (d)(3)(i).
            LookThroughRules &l = r.look_through;
            l = {};
            l.index_conditions = false;
            l.ctp_may_look_through = true;
            l.sector_share_inclusive = l.ctp_sector_share_inclusive = true;
            l.equity_index_buckets[0] = "12";
            l.equity_index_buckets[1] = "13";
            l.credit_index_buckets[0] = "19";
            l.credit_index_buckets[1] = "20";
            l.default_at_loss_given_default = true;
            // Funds. § .205(e)(1): any portion; (e)(3)(i): "closely tracks";
            // (e)(3)(iii)(B)(2): a sub-speculative share.
            l.fund_visible_share = 0.0;
            l.fund_index_is_choice = false; // (e)(3)
            l.fund_needs_daily_quotes = false;
            l.fund_quality = "SUB_SPECULATIVE";
            return r;
        }
    } // namespace

    const RuleSet &basel_mar21()
    {
        static const RuleSet rules = make_basel();
        return rules;
    }

    const RuleSet &eu_crr()
    {
        static const RuleSet rules = make_eu();
        return rules;
    }

    const RuleSet &eu_crr_relief_2026()
    {
        static const RuleSet rules = make_eu_relief();
        return rules;
    }

    const RuleSet &uk_pra_2027()
    {
        static const RuleSet rules = make_uk();
        return rules;
    }

    const RuleSet &us_final_2028()
    {
        static const RuleSet rules = make_us();
        return rules;
    }

    const RuleSet &rule_set(const std::string &wanted)
    {
        for (const RuleSet *r : {&basel_mar21(), &eu_crr(), &eu_crr_relief_2026(), &uk_pra_2027(), &us_final_2028()})
            if (wanted == r->name)
                return *r;
        throw InvalidInput("FRTB: unknown rule set '" + wanted + "' (BASEL, EU, EU_RELIEF, UK or US)");
    }

} // namespace quantModeling::frtb
