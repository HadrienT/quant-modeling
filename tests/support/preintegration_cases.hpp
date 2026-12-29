#ifndef QM_TESTS_SUPPORT_PREINTEGRATION_CASES_HPP
#define QM_TESTS_SUPPORT_PREINTEGRATION_CASES_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/instruments/scripted_product.hpp"
#include "quantModeling/market/valuation_context.hpp"
#include "quantModeling/models/equity/bates_sim_model.hpp"
#include "quantModeling/models/equity/bs_sim_model.hpp"

#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// The products and laws the generated code's analytic preintegration (issue
// #747) is checked on: path by path on the CPU (testPreintegrationIr.cpp),
// and by the kernels (gpu/testGpuPreintegration.cpp).

namespace quantModeling::test_support::preintegration
{
    inline const Date kToday = Date::from_iso("2027-01-04"); // the library's first date
    inline const std::map<Date, std::vector<double>> kFixings{{kToday, {100.0}}};

    inline std::string library(const std::string &name)
    {
        std::ifstream in(std::string(QM_PRODUCT_LIBRARY_DIR) + "/" + name + ".qms");
        std::stringstream text;
        text << in.rdbuf();
        if (text.str().empty())
            throw InvalidInput("no library script " + name);
        return text.str();
    }

    struct Case
    {
        std::string name, script;
    };
    inline const std::vector<Case> &cases()
    {
        static const std::vector<Case> all = {
            {"digital", library("digital-call")},
            {"reverse convertible", library("reverse-convertible")},
            {"up-and-out call", library("up-and-out-call")},
            {"double knock-out call", library("double-barrier-call")},
            {"double no-touch", library("double-no-touch")},
            {"phoenix", library("phoenix-autocall")},
            {"athena", library("athena-autocall")},
            // The knock-out sets differ from one payment to the next, one
            // side at a time; a payment before every barrier.
            {"sets by side", "2027-02-02\n    if spot() > 95 then pays 5 endIf\n"
                             "2027-04-01\n    knockOutBelow(80)\n"
                             "2027-09-01\n    knockOutBelow(82)\n    pays 7\n"
                             "2027-11-01\n    knockOutAbove(125)\n    knockOutBelow(70)\n"
                             "2028-01-03\n    knockOutBelow(85)\n    pays 100 + max(spot() - 110, 0)\n"},
            // Two levels of a side on one date.
            {"two levels", "2027-07-01\n    knockOutAbove(130)\n    knockOutAbove(120)\n    knockOutBelow(70)\n"
                           "    knockOutBelow(75)\n    pays max(spot() - 100, 0)\n"},
            // Rebates on both sides, a payment weighted before them.
            {"rebates by side",
             "2027-03-01\n    if spot() > 95 then pays 3 endIf\n2027-07-06\n    knockOutBelow(70)\n"
             "2028-01-04\n    knockOutAbove(110, 104)\n    if spot() < 90 then pays 1 endIf\n"
             "2028-07-06\n    knockOutBelow(75, 20)\n"
             "2029-01-04\n    knockOutAbove(120, 130)\n    if spot() > 100 then pays 100 endIf\n"},
            // Payments on several dates' spots, one read off an earlier date.
            {"several spots",
             "2027-07-06\n    n = 0\n    x = spot()\n    pays max(spot() - 90, 0) / 10\n    if spot() < 95 then n = "
             "1 endIf\n2028-01-04\n    knockOutAbove(115, 50 + max(x - 80, 0))\n    pays (1 + n) * min(spot(), "
             "105) / 20\n2029-01-04\n    knockOutAbove(120, 100 + n)\n    pays max(105 - spot(), 0) + n * spot()\n"},
            // Today's fixing decides too: a date the spot has not moved by.
            {"today", "2027-01-04\n    knockOutAbove(120)\n    k = spot()\n    if spot() > 95 then pays 1 endIf\n"
                      "2027-07-05\n    knockOutAbove(120)\n    if spot() > 100 then pays 0.1 * spot() endIf\n"},
        };
        return all;
    }

    enum class Law
    {
        BlackScholes,
        Euler,
        QE
    };

    /// Above Feller: the derivatives to the variance's parameters exist (#311).
    template <class T>
    std::unique_ptr<ISimulationModel<T>> make(Law law)
    {
        if (law == Law::BlackScholes)
            return std::make_unique<BlackScholesSimModel<T>>(T(100.0), T(0.05), T(0.02), T(0.22));
        auto m = std::make_unique<BatesSimModel<T>>(T(100.0), T(0.05), T(0.02), T(0.04), T(3.0), T(0.05), T(0.3),
                                                    T(-0.7), T(0.0), T(0.0), T(0.0), 1.0 / 48.0);
        m->set_variance_scheme(law == Law::QE ? mc::VarianceScheme::QE : mc::VarianceScheme::Euler);
        return m;
    }

    template <class T>
    ScriptedProduct<T> product(const std::string &script, bool terms = false)
    {
        ScriptSettings s;
        s.preintegration = true;
        s.terms_as_parameters = terms;
        return ScriptedProduct<T>(script, ValuationContext{kToday}, s, kFixings);
    }
} // namespace quantModeling::test_support::preintegration

#endif // QM_TESTS_SUPPORT_PREINTEGRATION_CASES_HPP
