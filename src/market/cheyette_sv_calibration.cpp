#include "quantModeling/market/cheyette_sv_calibration.hpp"

#include "quantModeling/engines/analytic/swap.hpp"
#include "quantModeling/market/calibration/objective_function.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace quantModeling
{
    namespace
    {
        constexpr Real kBp = 1e4;
        constexpr Real kMinAlpha = 1e-5, kMaxAlpha = 0.2, kMaxBeta = 3.0, kMinEpsilon = 1e-3, kMaxEpsilon = 3.0;

        /// The quotes of one expiry and tenor: one transform prices them all.
        struct Smile
        {
            Swaption swaption;
            SwaptionForward forward{};
            std::vector<std::size_t> quotes;
            std::vector<Real> strikes;
        };

        class SmileObjective final : public calibration::ObjectiveFunction
        {
          public:
            SmileObjective(const DiscountCurve &discount, const DiscountCurve &projection, const CheyetteSvParams &fixed,
                           const std::vector<SwaptionSmileQuote> &quotes, const CheyetteSvCalibrationSettings &settings)
                : discount_(discount), projection_(projection), fixed_(fixed), quotes_(quotes), transform_(settings.transform)
            {
                std::map<std::pair<Time, Time>, std::size_t> index;
                for (std::size_t i = 0; i < quotes.size(); ++i)
                {
                    const SwaptionSmileQuote &q = quotes[i];
                    const auto [it, fresh] = index.try_emplace({q.expiry, q.tenor}, smiles_.size());
                    if (fresh)
                    {
                        Swaption s(make_swap(q.expiry, q.tenor, 0.0, settings.fixed_frequency, settings.float_frequency), q.expiry);
                        const SwaptionForward f = swaption_forward(s, MultiCurve{discount, projection});
                        smiles_.push_back({std::move(s), f, {}, {}});
                    }
                    Smile &smile = smiles_[it->second];
                    smile.quotes.push_back(i);
                    smile.strikes.push_back(q.strike);
                    const SwaptionForward &f = smile.forward;
                    price_.push_back(bachelier_swaption(true, f.forward, q.strike, q.expiry, q.normal_vol, f.annuity));
                    vega_.push_back(std::max(bachelier_vega(f.forward, q.strike, q.expiry, q.normal_vol, f.annuity),
                                             0.2 * bachelier_vega(f.forward, f.forward, q.expiry, q.normal_vol, f.annuity)));
                }
            }

            std::size_t num_params() const override { return 3 * fixed_.alpha.size(); }
            std::size_t num_residuals() const override { return quotes_.size(); }

            CheyetteSvParams params(const std::vector<Real> &p) const
            {
                CheyetteSvParams out = fixed_;
                for (std::size_t b = 0; b < out.alpha.size(); ++b)
                {
                    out.alpha[b] = std::exp(p[3 * b]);
                    out.beta[b] = p[3 * b + 1];
                    out.epsilon[b] = std::exp(p[3 * b + 2]);
                }
                return out;
            }

            std::vector<Real> prices(const std::vector<Real> &p) const
            {
                const CheyetteSvModel model(params(p), discount_, projection_);
                std::vector<Real> out(quotes_.size());
                for (const Smile &s : smiles_)
                {
                    const std::vector<Real> v = cheyette_sv_swaptions(s.swaption.swap, s.swaption.expiry, s.strikes, model, transform_);
                    for (std::size_t k = 0; k < v.size(); ++k)
                        out[s.quotes[k]] = v[k];
                }
                return out;
            }

            std::vector<Real> model_vols(const std::vector<Real> &p) const
            {
                const std::vector<Real> v = prices(p);
                std::vector<Real> out(v.size());
                for (const Smile &s : smiles_)
                    for (const std::size_t i : s.quotes)
                        out[i] = bachelier_implied_vol(true, v[i], s.forward.forward, quotes_[i].strike, quotes_[i].expiry,
                                                       s.forward.annuity);
                return out;
            }

            std::vector<Real> residuals(const std::vector<Real> &p) const override
            {
                try
                {
                    std::vector<Real> r = prices(p);
                    for (std::size_t i = 0; i < r.size(); ++i)
                        r[i] = (r[i] - price_[i]) / vega_[i] * kBp;
                    return r;
                }
                catch (const InvalidInput &)
                {
                    // No price there: objective_function.hpp.
                    return std::vector<Real>(quotes_.size(), std::numeric_limits<Real>::infinity());
                }
            }

            std::vector<Real> weights() const override
            {
                std::vector<Real> w;
                for (const SwaptionSmileQuote &q : quotes_)
                    w.push_back(q.weight);
                return w;
            }

            std::vector<Real> lower_bounds() const override { return repeated({std::log(kMinAlpha), -kMaxBeta, std::log(kMinEpsilon)}); }
            std::vector<Real> upper_bounds() const override { return repeated({std::log(kMaxAlpha), kMaxBeta, std::log(kMaxEpsilon)}); }

          private:
            std::vector<Real> repeated(const std::vector<Real> &bucket) const
            {
                std::vector<Real> out;
                for (std::size_t b = 0; b < fixed_.alpha.size(); ++b)
                    out.insert(out.end(), bucket.begin(), bucket.end());
                return out;
            }

            const DiscountCurve &discount_, &projection_;
            CheyetteSvParams fixed_;
            const std::vector<SwaptionSmileQuote> &quotes_;
            CheyetteSvTransformSettings transform_;
            std::vector<Smile> smiles_;
            std::vector<Real> price_, vega_;
        };
    } // namespace

    CheyetteSvCalibration calibrate_cheyette_sv(const DiscountCurve &discount, const DiscountCurve &projection,
                                                const CheyetteSvParams &initial,
                                                const std::vector<SwaptionSmileQuote> &quotes,
                                                const CheyetteSvCalibrationSettings &settings)
    {
        // Its constructor checks the parameters.
        const CheyetteSvModel start(initial, discount, projection);
        if (quotes.size() < 3 * initial.alpha.size())
            throw InvalidInput("calibrate_cheyette_sv: fewer quotes than parameters");
        for (const SwaptionSmileQuote &q : quotes)
            if (!(q.expiry > 0.0) || !(q.tenor > 0.0) || !(q.normal_vol > 0.0) || !(q.weight >= 0.0) ||
                !std::isfinite(q.expiry + q.tenor + q.normal_vol + q.weight + q.strike))
                throw InvalidInput("calibrate_cheyette_sv: expiry, tenor and vol must be > 0, all finite");

        // A bucket is seen by the quotes that expire after its start.
        for (std::size_t b = 0; b < initial.alpha.size(); ++b)
        {
            const Time from = b == 0 ? 0.0 : initial.bucket_ends[b - 1];
            const auto seen = std::count_if(quotes.begin(), quotes.end(), [&](const SwaptionSmileQuote &q)
                                            { return q.weight > 0.0 && q.expiry > from; });
            if (seen < 3)
                throw InvalidInput("calibrate_cheyette_sv: a bucket needs three quotes that expire after its start");
        }

        const SmileObjective objective(discount, projection, initial, quotes, settings);
        std::vector<Real> x;
        for (std::size_t b = 0; b < initial.alpha.size(); ++b)
        {
            x.push_back(std::log(std::clamp(initial.alpha[b], kMinAlpha, kMaxAlpha)));
            x.push_back(std::clamp(initial.beta[b], -kMaxBeta, kMaxBeta));
            x.push_back(std::log(std::clamp(initial.epsilon[b], kMinEpsilon, kMaxEpsilon)));
        }
        calibration::LevenbergMarquardtSettings lm;
        lm.max_iterations = 60;
        lm.fd_step = 1e-4;
        lm.step_tol = 1e-7;
        lm.cost_tol = 1e-9;
        lm.jacobian_threads = std::max<std::size_t>(settings.threads, 1);
        lm.stop = settings.stop;
        CheyetteSvCalibration out;
        out.report = calibration::levenberg_marquardt(objective, std::move(x), lm);
        out.params = objective.params(out.report.params);
        out.model_vols = objective.model_vols(out.report.params);
        return out;
    }

} // namespace quantModeling
