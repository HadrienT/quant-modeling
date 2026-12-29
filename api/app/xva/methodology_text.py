"""What the page says about the computation: methodology sections and wrong-way scenarios."""

from __future__ import annotations

import math
from typing import TYPE_CHECKING, Dict, List, Tuple

if TYPE_CHECKING:  # pragma: no cover — xva_equity imports the portfolio modules
    pass
from ..schemas import MethodologySection
from .demos import PORTFOLIOS

_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "What is computed",
        [
            "If a counterparty defaults while a trade is worth something to the bank, "
            "the bank loses that value less what it recovers. The credit valuation "
            "adjustment (CVA) is the price of that risk today; the debit valuation "
            "adjustment (DVA) is the same thing seen by the counterparty about the "
            "bank. Both come from one object: the distribution of the future value "
            "of the netting set, date by date.",
            "Sign convention, Gregory's (4th edition): an adjustment is negative when "
            "it is a cost to the bank. Adjusted value = risk-free value + CVA + DVA "
            "+ FVA. CVA is negative or zero, DVA positive or zero.",
        ],
    ),
    (
        "Exposure",
        [
            "V(t) is the value of the netting set to the bank at a future date, after "
            "the payment of that date. Expected exposure EE(t) is the average of "
            "max(V(t), 0); expected negative exposure ENE(t) the average of "
            "min(V(t), 0), a negative number. Potential future exposure PFE(t) is a "
            "high quantile of V(t). EPE is the time average of EE; the Effective EPE "
            "(EEPE) of the Basel framework averages, over the first year, an EE that "
            "is not allowed to decrease.",
            "The values come from a simulation: thousands of paths of interest rates "
            "on a grid of dates that includes every payment date, and each trade "
            "repriced on each path at each date. Close-out netting is applied path by "
            "path: values add up before the positive part is taken.",
            "The adjustments are integrals over time. The value jumps at each "
            "payment, so the grid also has the day before it and, with collateral, "
            "the last day and the end of the margin period that follows it. Between "
            "two dates the exposure counts for the mean of its two values.",
        ],
    ),
    (
        "Interest-rate scenarios",
        [
            "Rates follow the one-factor Hull-White model, dr = (θ(t) − a r)dt + σ dW, "
            "fitted exactly to today's swap curve. In this model the price of every "
            "zero-coupon bond at a future date is a closed formula of one state "
            "variable, so swaps and European swaptions are repriced exactly on each "
            "path, without approximation.",
            "The two parameters are calibrated to the swaptions actually traded: the "
            "mean reversion a and the volatility σ that best reproduce the normal "
            "vols implied by traded premiums (see the Rates page). The swap curve is "
            "the median rate of the swaps traded on the latest day. These are "
            "medians of trades published by DTCC, not dealer quotes.",
        ],
    ),
    (
        "CVA and DVA",
        [
            "CVA = −LGD × Σ EE*(t_i) × S_bank(t_{i−1}) × PD_counterparty(t_{i−1}, t_i), "
            "where EE* is the discounted expected exposure, LGD = 1 − recovery, PD "
            "the probability that the counterparty defaults in the interval and "
            "S_bank the probability that the bank has not defaulted before: only the "
            "first default matters. DVA is the mirror image, on the negative "
            "exposure and the bank's own default. The unilateral CVA ignores the "
            "bank's default.",
            "Each figure carries its Monte-Carlo standard error, computed from the "
            "dispersion of the loss path by path. Rule of thumb shown next to it: "
            "CVA ≈ −credit spread × EPE × maturity.",
            "Unless a scenario of wrong-way risk is asked for, the model assumes that "
            "default is independent of the level of rates, and always that the two defaults are independent of each other.",
        ],
    ),
    (
        "Bermudans: value and exercise",
        [
            "A swap and a European swaption have an exact value on every path at "
            "every date under the model. A Bermudan does not: what it is worth "
            "depends on when it will be exercised. Its value today comes from a "
            "lattice, which goes backward from the last exercise date and keeps, on "
            "each one, the better of exercising and holding on. The same lattice "
            "gives its value at every date of the simulation, for a few levels of "
            "rates over the range the scenarios reach; polynomials join them, and "
            "each path reads its value there.",
            "Each path carries an exercise state. On an exercise date the holder "
            "enters the swap when it is worth more than keeping the option; from "
            "then on the trade is that swap, valued exactly. On the "
            "contracts tested (up to 30 years, 200 basis points in or out of the "
            "money), the value read this way is on every path within 0.001 % of the "
            "option's price today of what the lattice itself gives there, and the "
            "holder exercises on the same dates.",
        ],
    ),
    (
        "Trades written as scripts",
        [
            "A trade can be given as a script in the payoff language of the "
            "Scripting page, on interest rates: dated events that read the curve "
            "of their date with df(DATE), keep what they need in variables and "
            "pay with `pays`. The engine does not know what the trade is. It "
            "replays the script on every scenario, which gives its cash flows, "
            "and estimates its value at each date by American Monte-Carlo "
            "(Longstaff & Schwartz, 2001): on a separate, independent set of pilot "
            "paths, the cash flows still to come are regressed on the level of "
            "rates and on the script's own variables. The number of pilot paths is "
            "shown with the result. Zero-coupon bonds paying on the script's dates, "
            "whose value is known, serve as control variates: they take most of the "
            "noise off those cash flows. An annual swap written this way has the "
            "exposure and the CVA of the native swap within 0.2 %. An option is not a "
            "combination of bonds, so part of the noise stays: expect a few percent "
            "on the exposure measures of a margined netting set, the more pilot "
            "paths the closer. On the last date of the netting set the level of "
            "rates itself and options on it take the place of the bonds: a "
            "script that pays only then, such as a cash-settled swaption on its "
            "own, had under a CSA an effective EPE within 0.5 % of its closed form "
            "in our tests.",
            "This is the idea of Andreasen and Savine: the cash flows are the one "
            "description of a trade, and every calculation — value, exposure, "
            "capital — is run on them. So the capital of a scripted trade is the "
            "internal models method's, which reads the simulated exposure; the "
            "standardised approach would need a supervisory description the "
            "script does not carry. Its value today is a Monte-Carlo price, shown "
            "with its standard error, and "
            "ISDA SIMM, which needs sensitivities scenario by scenario, gives way "
            "to the regression model of the margin.",
        ],
    ),
    (
        "Wrong-way risk",
        [
            "Every figure above assumes that the counterparty's default has "
            "nothing to do with what it owes. Wrong-way risk is the case where it "
            "defaults more often precisely when it owes more. It is modelled as "
            "Hull & White (2012) do: the hazard rate depends on the value of the "
            "netting set, λ(t) = exp(a(t) + b × V(t)), with a(t) solved at each "
            "date so that the counterparty's CDS keeps its market spread, each "
            "scenario counting with its discount factor. The parameter moves "
            "default probability between scenarios; it does not change what the "
            "market pays for it.",
            "The parameter is entered per reference notional of 10 M: a value of "
            "10 multiplies the hazard by e^0.5 ≈ 1.65 in a scenario where the "
            "netting set is worth 5 % of the notional more. It has no market "
            "quote: it is a scenario, and the figure to read is the ratio of the "
            "CVA with it to the independent CVA, shown side by side. Under a "
            "collateral agreement the effect nearly disappears for swaps: the "
            "exposure is then the move of the value over ten days, which is no "
            "larger where the value is high. With options it remains, since their "
            "value moves more in some scenarios than in others. Funding, margin and capital adjustments keep the "
            "market survival curve; on request (wrong_way_everywhere) each is also "
            "given with the survival of the counterparty on each scenario, beside "
            "them: where the counterparty defaults with the value, the bank funds "
            "less and holds less capital in the scenarios where these cost most.",
            "Solving a(t) on the simulated scenarios adds noise of its own, and "
            "cancels some: the standard errors shown count it, scenario by "
            "scenario.",
        ],
    ),
    (
        "Initial margin and MVA",
        [
            "Under the margin rules for non-cleared derivatives each party also "
            "posts initial margin, held apart, sized to cover 99 % of the move of "
            "the netting set's value over the margin period of risk. Pricing it "
            "needs that margin in every scenario at every date. It is projected by "
            "regression (Anfuso, Aziz, Giltinan & Loukopoulos, 2017): on the "
            "simulated paths, the squared move of the value over the next ten days "
            "is regressed on the value, which gives its conditional standard "
            "deviation; the margin is 2.33 times it, the 99 % quantile of a normal "
            "move. This is a model of the margin, not the industry's rule (ISDA "
            "SIMM works from sensitivities): if you give today's actual margin, the "
            "whole profile is scaled to start from it.",
            "When every trade is a swap or a swaption, the margin is "
            "instead ISDA SIMM itself (methodology version {simm_version}, interest "
            "rate risk class), computed in every scenario at every date from the "
            "sensitivities of that scenario: the PV01 at each of the twelve "
            "vertices of the curve, weighted by ISDA's risk weights and aggregated "
            "with its correlations, plus the vega and curvature of the options. The "
            "sensitivities come from the closed forms, not from a bump: each cash "
            "flow's sensitivity to its own zero rate, shared between the two "
            "vertices around it; for an option, its vega at the normal volatility "
            "its price implies. {simm_rates} SIMM is "
            "calibrated on a period of stress and comes out about one and a half "
            "times the regression model's margin, and more than twice on a Bermudan.",
            "A Bermudan's sensitivities "
            "are those of the exercise its lattice decides, tabulated before the "
            "simulation and read in every scenario; its vega is split between the "
            "European swaptions on its exercise dates.",
            "A script takes SIMM when it is asked for by name. The script is "
            "differentiated along independent paths, run again with a condition "
            "turned where a path is close to it, and those derivatives are regressed "
            "on the state of the scenario, as its value is.",
            "The margin received and the margin posted are two amounts. Each party "
            "computes what it collects from its own sensitivities, so the margin "
            "the bank posts is the SIMM of the opposite sensitivities. Delta and "
            "vega come out the same; the curvature, which charges the side that "
            "faces an option holder's gains, does not: on a bought swaption the "
            "bank receives more than it posts, on a sold one it posts more. Swaps "
            "alone have no curvature, and one amount both ways. The regression, "
            "which bounds the move of the value on either side, also gives one "
            "amount. CVA, PFE and KVA are computed under the margin received; DVA "
            "is computed under the margin posted, and the MVA is its cost.",
            "With that margin the exposure is what is left beyond it, on about one "
            "path in a hundred: the CVA almost disappears. What replaces it is the "
            "cost of funding the margin posted, MVA = −Σ E[D × IM](t) × survival of "
            "both parties × funding spread × Δt. Segregated margin funds nothing, so "
            "the funding adjustments stay those of the variation margin.",
        ],
    ),
    (
        "ColVA",
        [
            "A collateral agreement pays a rate on the cash it holds. When that "
            "rate is the overnight rate the trades are discounted at, nothing is "
            "gained or lost: this is why collateralised trades are discounted on "
            "the OIS curve (Piterbarg, 2010). When it differs, ColVA = −Σ E[D × "
            "collateral held](t) × survival of both parties × (rate paid − discount "
            "rate) × Δt: a cost when the bank holds collateral on which it pays "
            "more.",
        ],
    ),
    (
        "Capital and KVA",
        [
            "Two regulatory charges are projected. By default the exposure at default is the "
            "standardised approach's (SA-CCR, Basel framework CRE52): 1.4 × "
            "(replacement cost + multiplier × add-on). At a future date the add-on "
            "comes from the trades that are left, the same in every scenario; the "
            "replacement cost and the multiplier come from the value, and the "
            "margin held, in the scenario. The default-risk capital is the IRB "
            "formula on that exposure (CRE31, with the PD floor of 0.05 % of "
            "CRE32.4, the foundation LGD of CRE32.6 and an effective maturity "
            "capped at five years, CRE32.46); the CVA capital is the reduced basic "
            "approach (BA-CVA, MAR50), with the sector and investment-grade risk "
            "weight of the counterparty and no cap on the maturity (MAR50.15).",
            "The probability of default of that formula is a historical frequency: "
            "the share of the issuers of the counterparty's rating category that "
            "defaulted within a year, averaged over the years on record (S&P's "
            "corporate ratings, as the agency reports them to ESMA). It is not the "
            "probability the credit spread implies, which the CVA uses: a spread "
            "also pays for bearing the risk, and implies several times more "
            "defaults than have been observed. A probability of default can be "
            "entered instead.",
            "The other way to the exposure at default is the internal models "
            "method (CRE53): 1.4 × the Effective EPE, the average over the coming "
            "year of the expected exposure made non-decreasing, read off the "
            "simulation itself with its collateral. Its effective maturity is a "
            "ratio of areas under the exposure profile (CRE53.20), capped at five "
            "years for the default charge and not for the CVA charge, whose "
            "supervisory discount it replaces (MAR50.15). It needs no description "
            "of the trades, so it is the method of a netting set that holds a "
            "script; on swaps it can be asked for, to compare. The profile comes "
            "from the pricing simulation, which the rule allows. Two things a bank's "
            "approved model does are options here, off by default.",
            "The stressed calibration (CRE53.7): the capital is the larger of the one "
            "under the current volatility of the rate and the one under the "
            "volatility of a stress period, on the same draws. The default-risk "
            "charge decides, date by date, and the CVA charge follows with the same "
            "exposure. The rule compares the whole portfolio of the bank; here it is "
            "this netting set. The stress period is the most volatile three years of "
            "the three-month Treasury rate during which the spread of Baa corporate "
            "bonds over the ten-year Treasury was above its average (CRE53.51); its "
            "volatility is realised, whereas the current one is implied from "
            "swaptions.",
            "The exposure at default path by path: by default the exposure of a "
            "future date is the one expected today, the same in every scenario. "
            "Asked for path by path, the expected exposures of the year after each "
            "date are regressed on where each scenario is then, and their running "
            "maximum taken in each scenario: what the bank would compute there. A "
            "scenario that is high keeps its exposure as a floor for its whole "
            "year, so the expected exposure at default is higher than with the "
            "expected profile; the default-risk charge need not be, its five-year "
            "cap on the maturity then applying in each scenario.",
            "KVA = −Σ E[D × capital](t) × survival of both parties × cost of capital "
            "× Δt (Green, Kenyon & Dennis, 2014). A European option's supervisory "
            "delta (CRE52.40) is taken on each path at that path's underlying "
            "price — the forward swap rate under a swaption, the spot under an "
            "equity option — with the time left to its exercise; after its "
            "exercise date it is carried as its underlying where it ended in the "
            "money and is gone where it did not. A Bermudan keeps today's "
            "moneyness and, after its last exercise date, is carried as its "
            "underlying swap. The market-risk capital of the hedges is not included.",
            "The leverage ratio is the other requirement, computed when it is asked "
            "for: Tier 1 capital of a fixed share, 3 % in the Basel text (LEV20.7), "
            "of an exposure that ignores risk — 1.4 × (the value less the cash "
            "variation margin of the day, floored at zero, + the SA-CCR add-on "
            "with a multiplier of one). Initial margin takes nothing off it, and "
            "the variation margin is assumed to be cash that meets LEV30.24. A bank "
            "holds the larger of the two requirements for all its business: the "
            "costs are compared, never added.",
        ],
    ),
    (
        "Credit curves",
        [
            "No free source publishes CDS spreads by name. The counterparty and the "
            "bank are given a rating, and the rating a spread: the option-adjusted "
            "spread of the ICE BofA US corporate index of that rating (FRED). The "
            "hazard rate is the constant default intensity that reprices a five-year "
            "CDS at that spread, about spread / (1 − recovery).",
            "These are bond spreads, which differ from CDS spreads by a basis and "
            "include a liquidity premium: a proxy, as banks use for counterparties "
            "without a traded CDS.",
        ],
    ),
    (
        "Collateral",
        [
            "Under a collateral agreement (CSA) the party that is owed money receives "
            "variation margin: the value above a threshold, called when the change "
            "exceeds a minimum transfer amount. What remains is the margin period of "
            "risk: if the counterparty defaults at t, the collateral in hand is the "
            "one called on the value some days earlier (ten business days by "
            "regulatory convention), and the exposure is V(t) − C(t − MPoR).",
            "Coupons paid during that period matter: where the bank pays a coupon the "
            "value jumps while the collateral still reflects the value before it, "
            "which shows as spikes in the exposure. The treatment can be changed "
            "(both parties keep paying, both stop, or only the bank keeps paying).",
            "The comparison with the uncollateralised netting set is made on the same "
            "paths.",
        ],
    ),
    (
        "Two measures: prices and risks",
        [
            "CVA is a price: its exposure is computed on risk-neutral scenarios, "
            "calibrated to option prices. PFE and credit limits are risk measures — "
            "how large the exposure can really get — and are computed on scenarios "
            "that follow the historical behaviour of rates, dr = a(θ − r)dt + σ dW, "
            "estimated on the 3-month Treasury yield since 1990. In both cases each "
            "trade is valued on each path by the market-calibrated model: only the "
            "probability of the scenarios differs.",
            "The historical volatility σ is well determined by the data. The mean "
            "reversion a and the long-run rate θ are not: they change entirely with "
            "the estimation window, and θ drives the result (a long-run rate below "
            "today's makes payer swaps lose value on average). They are shown with "
            "their standard errors and can be set by hand.",
            "Under a CSA the risk measures carry the same collateral as the price: "
            "variation margin and, when initial margin is exchanged, the margin "
            "model fitted on the pricing scenarios, read on each historical scenario "
            "at that scenario's value. What the PFE then shows is what the margin "
            "leaves of the move over the margin period of risk.",
        ],
    ),
    (
        "The share of each trade",
        [
            "Stand-alone CVA: the trade as if it were alone. Incremental CVA: the CVA "
            "of the netting set minus its CVA without the trade — the price to charge "
            "for adding it, positive when the trade reduces the risk. Marginal CVA: "
            "the Euler allocation, the trade's value on the paths where the netting "
            "set is positive; the shares add up to the total. Under wrong-way risk "
            "the default probability of each scenario, that of the whole set, is "
            "held while the trade's size moves, so the shares still add up. There is no exact "
            "allocation under a CSA with a threshold or a minimum transfer amount.",
        ],
    ),
    (
        "Where the paths are valued",
        [
            "Swaps and European swaptions have a closed-form value under the model. "
            "When the server has graphics cards, their paths are valued there: one "
            "GPU thread per path draws the random numbers the CPU would have drawn "
            "and applies the same formulas. The scenarios are identical and the "
            "values agree to about fourteen digits; the last ones differ because a "
            "graphics card does not compute an exponential exactly as a processor "
            "does. The result is the same, bit for bit, on one card or on two.",
            "When every trade is valued there, the figures themselves — exposure, "
            "initial margin, adjustments, each trade's share, capital — are reduced "
            "on the card, and the paths never come back. "
            "Otherwise the value of every trade on every path is read on the CPU. "
            "Both routes give the same figures on the same paths, to a billionth of "
            "their value; the response says which one was taken.",
            "A Bermudan is valued there too: its value as a function of rates, and "
            "the exercise rule with it, is computed on the CPU, and the card "
            "evaluates it. So does SIMM on every path, from the sensitivities of "
            "each scenario, unless the portfolio holds a Bermudan or the sensitivities "
            "are taken to market rates. A scripted trade, whose cash flows the script replays, "
            "stays on the CPU. The response says where the paths ran and why.",
        ],
    ),
    (
        "Sources",
        [
            "Gregory, The xVA Challenge: Counterparty Risk, Funding, Collateral, "
            "Capital and Initial Margin, 4th ed., Wiley, 2020.",
            "Andreasen & Savine, Modern Computational Finance: Scripting for "
            "Derivatives and xVA, Wiley, 2021.",
            "Pykhtin & Zhu, A Guide to Modelling Counterparty Credit Risk, GARP Risk "
            "Review, 2007.",
            "Andersen, Pykhtin & Sokol, Rethinking the Margin Period of Risk, Journal "
            "of Credit Risk, 2017.",
            "Basel Committee on Banking Supervision, Basel Framework, CRE53 (internal "
            "models method: Effective EE, Effective EPE).",
            "European Securities and Markets Authority, Central Repository (CEREP): "
            "default statistics reported by the credit rating agencies. The default "
            "rates of this page were drafted using material downloaded from ESMA's "
            "website; ESMA does not endorse this publication.",
        ],
    ),
]


_SENSITIVITY_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "What is computed",
        [
            "The derivative of each adjustment — CVA, DVA, the funding cost FCA and "
            "the funding benefit FBA — to every quote the market gives: each par "
            "swap rate of the curve, each swaption volatility the model was "
            "calibrated to, the credit spread of each party, the funding spreads. "
            "It is the hedge: how much the adjustment moves when a quote moves, "
            "per unit of the quote. A sensitivity to a rate of 1 000 000 means "
            "100 per basis point.",
            "Every figure comes with its Monte-Carlo error, measured as the "
            "dispersion of the sensitivity over batches of 64 scenarios.",
        ],
    ),
    (
        "Adjoint differentiation",
        [
            "Bumping each input and running the simulation again costs two runs "
            "per input. The adjoint method (Giles & Glasserman, 2006; Savine, "
            "2018) gets all of them from one run: every operation of the "
            "valuation is recorded on a tape, then the tape is read backwards, "
            "carrying the derivative of the result to each operation in turn. The "
            "cost is a small multiple of one valuation, whatever the number of "
            "inputs; the page shows the multiple measured on this run.",
            "The set-up — the curve, the model, the coefficients of every trade, "
            "the default probabilities — is recorded once. Each scenario is then "
            "recorded, read backwards and erased, so the memory is that of one "
            "scenario: the check-pointing of Savine's book.",
        ],
    ),
    (
        "From the model to the market",
        [
            "The simulation is written in zero rates, in the two parameters of "
            "Hull-White and in hazard rates; the market quotes swap rates, "
            "swaption volatilities and credit spreads. Each quote determines the "
            "model's inputs through a calibration — the bootstrap of the curve, "
            "the fit of the two parameters to the volatilities, the bootstrap of "
            "the hazard rates — and the calibration is differentiated at its "
            "solution, by the implicit function theorem, not through its "
            "iterations. A swap rate therefore moves the adjustment three ways: "
            "through the curve, through the model recalibrated on that curve, and "
            "through the hazard rates, which reprice the same credit spreads on "
            "it.",
            "Checked against the direct calculation: move a quote, rebuild the "
            "curve, calibrate again, price again on the same scenarios.",
        ],
    ),
    (
        "What a path-by-path derivative misses",
        [
            "A swaption that is exercised becomes a swap; one that is not becomes "
            "nothing. Scenario by scenario that choice does not move when the "
            "curve moves a little, so a naive derivative ignores the scenarios "
            "that change sides — more than a tenth of the sensitivity of a bought "
            "swaption to the 10-year rate. The choice is replaced by a narrow "
            "ramp (a twentieth of a standard deviation of the swap's value on "
            "each side), which recovers them and changes the CVA by a few "
            "thousandths of a percent. A minimum transfer amount makes the "
            "collateral jump in the same way; that jump is left out, and said so.",
        ],
    ),
    (
        "SA-CVA",
        [
            "The standardised approach for CVA risk (Basel framework, MAR50.42 to "
            "50.77) computes capital from sensitivities of the regulatory CVA — "
            "the unilateral one, without the bank's own default. Three sets of "
            "factors matter for interest-rate trades in one currency: the delta "
            "to the risk-free yield at 1, 2, 5, 10 and 30 years; the vega, to a "
            "relative shift of every volatility; the delta to the counterparty's "
            "credit spread at 6 months, 1, 3, 5 and 10 years. Each sensitivity is "
            "multiplied by a supervisory risk weight, the weighted sensitivities "
            "of a class are aggregated with supervisory correlations, and the "
            "classes add up. The text allows the sensitivities to be computed by "
            "adjoint differentiation (MAR50.47, FAQ 1).",
            "The swap-rate sensitivities are spread over the five prescribed "
            "tenors by linear interpolation. The multiplier is the default of 1.",
            "The capital is that of an unhedged CVA; next to it, when asked for, "
            "that of the CVA with hedges offsetting a share of each sensitivity, "
            "tenor by tenor. Hedges net against the CVA and leave a disallowance, "
            "1 % of the sum of their squared weighted sensitivities (MAR50.53). "
            "Under the basic approach only credit default swaps are eligible "
            "(MAR50.18): the hedges of rates, currency and shares then carry "
            "market-risk capital (MAR50.11), given here by the FRTB standardised "
            "approach for a trading book that holds nothing else, a vega at an "
            "expiry of one year and without curvature.",
        ],
    ),
    (
        "Trades with early exercise",
        [
            "A Bermudan swaption or an American option is worth here, on a scenario, "
            "what a regression fitted on independent pilot paths says. For a "
            "Bermudan the valuation reads a lattice instead, so its adjustments "
            "differ slightly from those of this run. The fitted "
            "coefficients depend on the market too: holding them fixed would miss "
            "most of the sensitivity to the volatility. They solve a least-squares "
            "problem, whose solution is differentiated: the pilot paths are run "
            "once more with the derivative of every amount to every input, and the "
            "slopes of the coefficients then enter the tape.",
            "Two decisions depend on the market as well. On the pilot paths each "
            "option keeps the exercise date it had: at the best rule, moving the "
            "date a little changes nothing to first order (the envelope theorem). "
            "The fitted rule is close to the best one, not equal to it, which is "
            "the approximation. On the scenarios of the exposure that argument "
            "does not hold, because an exercised option is no longer exposed: "
            "there the exercise is a narrow ramp, as for a swaption.",
        ],
    ),
    (
        "Not covered",
        [
            "Scripts, an initial margin that is SIMM on every path, a jump at the "
            "counterparty's default, a hazard rate that follows the level of rates, "
            "and a capital with a stressed calibration or an "
            "exposure at default path by path are not differentiated.",
        ],
    ),
    (
        "Sources",
        [
            "Giles & Glasserman, Smoking adjoints: fast Monte Carlo Greeks, Risk, "
            "2006.",
            "Savine, Modern Computational Finance: AAD and Parallel Simulations, "
            "Wiley, 2018.",
            "Andreasen & Savine, Modern Computational Finance: Scripting for "
            "Derivatives and xVA, Wiley, 2021 (smoothing of discontinuities).",
            "Capriotti & Giles, Fast correlation Greeks by adjoint algorithmic "
            "differentiation, Risk, 2010.",
            "Basel Committee on Banking Supervision, Basel Framework, MAR50 "
            "(minimum capital requirements for CVA risk).",
        ],
    ),
]


_TWO_FACTOR_SENSITIVITY_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "With a second currency or a share",
        [
            "The simulation then has more than one source of randomness — the dollar "
            "rate, and a euro rate with the exchange rate, or the shares — and so has "
            "the adjoint pass: the same algorithm, on the transitions of the joint "
            "model. Every trade is still a formula of the scenario: a forward and a "
            "cross-currency swap are known cash flows, an equity option is Black's "
            "formula on the forward of the scenario, a euro swap is read on the euro "
            "rate and converted at the exchange rate of the scenario.",
            "The volatility of the exchange rate or of the share in the model is not "
            "quoted: it is set so that one option has its market volatility, and "
            "that calibration depends on the rate models and on the correlations. "
            "The sensitivities shown hold the market volatility fixed, so a move of "
            "a swaption volatility also counts what it does to the share's or the "
            "exchange rate's volatility in the model.",
            "The other options on the share are valued on the day's smile. That smile "
            "follows the share, each volatility staying with its distance from the "
            "forward in proportion, and the share's market volatility moves "
            "all of them by about the same relative amount: the vega is that of the "
            "whole smile, not of one strike.",
            "Beside the swap rates, swaption volatilities and credit spreads, the "
            "second factor has its own: the price of the share or the exchange rate "
            "(the delta of the adjustment), its market volatility (the vega), the "
            "dividend yield, and the correlations; with several shares each has its "
            "own, and each pair of shares its correlation; next to the euro each share "
            "also has one with the euro rate and one with the exchange rate. The "
            "correlations are historical "
            "estimates: their sensitivities measure what an estimation error costs.",
            "The euro side is reported to its own quotes, like the dollar side: the "
            "Euribor swap rates its curve is bootstrapped from and the euro swaption "
            "volatilities its rate model is calibrated on. A quote moves alone, and "
            "the euro curve, the euro rate model and the exchange rate's volatility "
            "in the model follow it.",
        ],
    ),
    (
        "SA-CVA with a second currency or a share",
        [
            "The dollar is the reporting currency. The euro has its own bucket of "
            "the interest-rate class: the same five tenors and risk weights, a "
            "correlation of 50 % with the dollar's (MAR50.54 to 50.58). The exchange "
            "rate adds the foreign-exchange class: a relative shift of the spot at a "
            "risk weight of 11 %, one of its volatility at 100 % (MAR50.59 to 50.62).",
            "A share adds the equity class (MAR50.70 to 50.73): a relative shift of "
            "the price of every name of its bucket, and one of their volatilities. The "
            "bucket depends on the size, region and sector of the issuer, which the "
            "store does not hold: without one in the request a share goes to the "
            "other-sector bucket, as the text asks for an issuer that cannot be "
            "assigned, at the highest delta risk weight, 70 %. Only the S&P 500 is "
            "taken as a qualified index (bucket 12) without being told. A fund on an "
            "index is a share until the request says otherwise. The names of a bucket "
            "move together, so a gain on one offsets a loss on another in full; the "
            "correlation of two buckets is 15 % among 1 to 10, 45 % between them and an "
            "index, and nil with the other sector (MAR50.71).",
            "Each shift is relative and of a market quantity: the volatility moved is "
            "the market's, and the model has one per share and one for the exchange "
            "rate, so that moving it is moving all of them. The text has no risk factor "
            "for a dividend yield or a correlation: their sensitivities are shown but "
            "are not in the capital.",
        ],
    ),
]


_TERM_STRUCTURE_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "A volatility that changes with time",
        [
            "The request asks for the volatility of the exchange rate, or of each "
            "share, to follow the market's term structure. It is constant by period "
            "and fitted expiry by expiry: between two expiries it is the one that "
            "gives the later option its market volatility, the earlier ones being "
            "known. The forward's variance also holds the moves of the interest "
            "rates, which are taken out first. Every expiry kept is repriced exactly, "
            "and each step of the simulation is still drawn exactly.",
            "For the exchange rate the expiries are those with enough straddles; for "
            "a share, expiries of its smile, each read as far from the forward, in "
            "proportion, as the option the share is calibrated on. An expiry whose "
            "volatility would need a negative variance after the one before it is "
            "left out and named in the warnings, never corrected in silence. After "
            "the last expiry the last period's volatility goes on.",
            "What it changes is when the price moves, not how much by the last "
            "expiry: the exposure in between, and the options that expire there. "
            "It is not a smile: the exchange rate or the share is still lognormal. The "
            "smile of a share enters by its options, each valued on it.",
            "The sensitivities are to each expiry's market volatility: raising one "
            "raises the volatility before it and lowers the one after. SA-CVA's vega "
            "moves them all by the same relative amount (MAR50.62 and 50.73).",
        ],
    ),
]


_HELD_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "Margin, capital and wrong-way risk",
        [
            "Three quantities are solved on all the scenarios together: the "
            "regression that gives the initial margin, the exposure expected by the "
            "internal models method, and the level a(t) that keeps the CDS repriced "
            "when the hazard rate follows the value. They move with the market, and "
            "holding them fixed would give wrong sensitivities.",
            "Each comes from equations summed over the scenarios. A scenario "
            "therefore carries its share of those equations, weighted so that the "
            "total does not depend on the quantity solved: its derivative, taken "
            "alone, then holds the whole effect. Checked against moving each input "
            "and solving everything again.",
            "The errors take in the noise of what is solved: it is solved again on "
            "eight groups of scenarios, and the spread between the groups is the "
            "error shown.",
        ],
    ),
]


def sensitivities_methodology(
    two_factors: bool = False,
    term_structure: bool = False,
    issuers: bool = False,
    held: bool = False,
) -> List[MethodologySection]:
    """`held`: an initial margin, a capital or wrong-way risk."""
    sections = (
        _SENSITIVITY_SECTIONS
        + (_HELD_SECTIONS if held else [])
        + (_TWO_FACTOR_SENSITIVITY_SECTIONS if two_factors else [])
        + (_TERM_STRUCTURE_SECTIONS if term_structure else [])
        + (_ISSUER_SECTIONS if issuers else [])
    )
    return [MethodologySection(title=t, paragraphs=p) for t, p in sections]


_ISSUER_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "Named issuers",
        [
            "CDS quotes by name are not free, but the trades are published by DTCC "
            "under the SEC's dissemination rule. For a named issuer the hazard rate "
            "is a step function of time that reprices, at each maturity traded at "
            "least twice in the last two weeks, the standard contract at the median "
            "quoted spread of those trades. After the last maturity, five years for "
            "most, it is held at its mean up to there, which keeps the spread flat: "
            "nothing traded says more. Spreads mostly rise with maturity, so the CVA "
            "of a longer netting set is rather too small.",
            "A party that is not named, or whose trades give no such curve that day, "
            "has the spread of its rating: the option-adjusted spread of the ICE BofA "
            "US corporate index (FRED), as the hazard rate that reprices a five-year "
            "CDS at it. The notes under the result say which each has. European banks are "
            "all in that case: their trades are published as an amount that two "
            "spreads explain, one on each side of the coupon, and no source says "
            "which. A rating's spread comes from bonds and holds a liquidity premium, "
            "so a CVA on it does not compare with one on CDS.",
            "The rating still sets what the regulation reads from it: the "
            "probability of default and the risk weight of the capital.",
        ],
    ),
]


_REAL_WORLD_CURRENCIES_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "The real-world measure in two currencies",
        [
            "The risk measures are computed on scenarios in which both short rates "
            "and the exchange rate move as they have, dr = a(θ − r)dt + σ dW for each "
            "rate and dS/S = μ dt + σ dW for the exchange rate, with their three "
            "correlations. The three are estimated together, by maximum likelihood "
            "on weekly observations of the 3-month Treasury yield, the ECB's 3-month "
            "AAA government rate and the ECB reference rate: weekly, because the "
            "three are fixed at different hours of the day. Each trade is still "
            "valued on each path by the market-calibrated model.",
            "The exchange rate does not follow the difference of the two rates here, "
            "as it does in the pricing scenarios: covered interest parity prices a "
            "forward, it does not forecast. By default no change is expected (μ = 0): "
            "models have done no better at forecasting an exchange rate, and even "
            "decades of history leave its drift poorly known. A rate whose "
            "history shows no mean reversion moves around today's level.",
            "Source: Zellner, An efficient method of estimating seemingly unrelated "
            "regressions, Journal of the American Statistical Association, 1962; "
            "Meese & Rogoff, Empirical exchange rate models of the seventies, "
            "Journal of International Economics, 1983.",
        ],
    ),
]

_TWO_CURRENCY_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "Two currencies",
        [
            "Each currency has its own interest rate, a one-factor Hull-White model "
            "calibrated on that currency's swap curve and swaption trades. The "
            "exchange rate is lognormal, and the three move together through three "
            "correlations. Everything is valued in dollars: a euro trade is worth its "
            "value in euros, on the euro rate of the scenario, times the exchange "
            "rate of the scenario.",
            "What is simulated is not the spot but the forward exchange rate to the "
            "last date of the netting set, F(t, T*) = S(t) P_EUR(t, T*) / P_USD(t, T*). "
            "It has no drift under the measure the simulation runs in, and a "
            "volatility known in advance, so the three factors are jointly Gaussian "
            "and each step is drawn exactly, whatever its length. The spot is read "
            "back from the forward and the two rates. Seen from the dollar measure, "
            "the euro rate carries a drift −ρ σ_EUR σ_S, the quanto adjustment.",
            "Source: Brigo & Mercurio, Interest Rate Models — Theory and Practice, "
            "2nd ed., Springer, 2006, §14.3; Piterbarg, Smiling hybrids, Risk, 2006.",
        ],
    ),
    (
        "The volatility of the exchange rate",
        [
            "Implied FX volatilities are not published for free, but the trades are: "
            "every FX option dealt by a US person is published with its premium by "
            "DTCC's swap data repository. An option's premium says little without "
            "the forward it was struck against, and the store holds one spot fixing "
            "a day while the rate moves by half a percent in a session. A straddle "
            "— a call and a put with the same strike, traded together — carries its "
            "own forward by put-call parity, C − P = DF (F − K), and with it the "
            "volatility that reprices either leg. The term structure is the median "
            "over the at-the-money straddles of each expiry.",
            "The model's spot volatility is the one that gives the option of the "
            "calibration expiry its market volatility. The model then gives a "
            "volatility to every expiry — the forward also carries the volatility "
            "of both rates — and the table shows it next to the market's. One "
            "number cannot follow a term structure: the fit is exact at one expiry.",
            "Source: Garman & Kohlhagen, Foreign currency option values, Journal of "
            "International Money and Finance, 1983.",
        ],
    ),
    (
        "The correlations",
        [
            "Between dollar and euro rates, and of each with the exchange rate. "
            "No freely published price implies them — quanto and cross-currency "
            "options do, and are not disseminated — so they are estimated on three "
            "years of weekly changes of the five-year yields of each currency and of "
            "the ECB's reference rate, with a 95 % confidence interval. Weekly, "
            "because the series are not observed at the same hour and daily changes "
            "would bias the estimate towards zero.",
            "A cross-currency swap's exposure is that of its final exchange of "
            "notionals: Gregory, The xVA Challenge, 4th ed., Wiley, 2020, the "
            "exposure profiles of the chapter on future value and exposure.",
        ],
    ),
]


_EQUITY_SECTIONS = [
    (
        "Equity options in the netting set",
        [
            "A share is simulated with the interest rate: its price is lognormal, "
            "the rate follows Hull-White, and the two are correlated. Technically "
            "the share takes the place the second currency has in the two-currency "
            "model — its price is the exchange rate, its dividend yield a foreign "
            "rate that is known and does not move (Brigo & Mercurio, Interest Rate "
            "Models, 2nd ed., Springer, 2006, §14.3 and appendix B on equity under "
            "stochastic rates).",
            "A European option is then a closed form on every scenario: Black's "
            "formula on the forward price of that scenario, with the variance the "
            "forward still has to accumulate until the expiry, which is known "
            "today. A bought option is an asset until it expires, pays its "
            "intrinsic value then, and is nothing after; a sold one is a negative "
            "quantity. Options are settled in cash, each on one share.",
            "An American option has no such formula. It is the European one plus the "
            "right to exercise early, and only that right is estimated by "
            "regression: on independent pilot paths, what exercising is worth above "
            "the European is regressed at each date on the share's price and on the "
            "interest rate, which together make the scenario (Longstaff & Schwartz, "
            "Valuing American Options by Simulation, Review of Financial Studies, "
            "2001). Each scenario then carries its exercise state: the holder "
            "exercises when the payoff is worth more than waiting, the payoff is "
            "paid, and the exposure is zero from then on. The exercise dates are "
            "those of the simulation — every week for a month, every month to two "
            "years, every quarter beyond — or the option's own when it has fewer. "
            "The supervisory add-on of the capital takes its latest exercise date, "
            "and stops on the scenarios that have exercised.",
            "A digital option is a closed form too. The other products on one share "
            "— barriers, options on an average, lookbacks, reverse convertibles, "
            "autocalls, variance swaps — are their own payoff script, played on every "
            "scenario on the dates of the contract: every close of a daily barrier is "
            "simulated, even between two dates of the exposure profile, and the closes "
            "already past are the stored ones. What the script goes on to pay is "
            "regressed on what the scenario knows: the share, the interest rate, and "
            "what the script remembers (the average so far, the highest close, the "
            "level it started from), with one regression for each state of a barrier. "
            "Once knocked out or redeemed, it is worth nothing. The move of the share "
            "and of a straddle until the last date, whose cost is known, take part of "
            "the noise out. The supervisory approach describes a digital option (a "
            "collar of two European options around its strike) and an option on an "
            "average (by its average so far), not the others: a netting set that holds "
            "one has its exposure at default read off the simulation.",
            "A netting set may hold options on several shares. Each share has its "
            "own price, volatility and dividend yield under the one interest rate, "
            "and every pair of them is correlated: options on shares that move "
            "together gain and lose value together, so the exposure to bought "
            "options peaks higher than if the shares were independent, while an "
            "option sold on one share offsets more of one bought on another.",
            "The share's volatility in the model is set so that the option the "
            "model is calibrated on has its market Black volatility: the implied "
            "volatility of the day's smile at its strike and expiry, or the "
            "share's realised volatility over 63 business days when no option "
            "chain is stored (a proxy, said in the warnings).",
            "The other options are not valued at that volatility but on the day's "
            "smile. For each of their expiries it gives the market's law of the share, "
            "and the simulated share is mapped to it, quantile by quantile: an option "
            "is written on the mapped share, and is worth its own implied volatility "
            "whatever its strike, today and on average at every later date. This is "
            "the functional of a Markov-functional model (Hunt, Kennedy & Pelsser, "
            "Markov-functional interest rate models, Finance and Stochastics, 2000), "
            "whose driver is the simulated share; the market's law comes from the "
            "slope of the smile (Breeden & Litzenberger, Prices of State-Contingent "
            "Claims Implicit in Option Prices, Journal of Business, 1978). On every "
            "scenario a call spread stays between nothing and its width, and a call "
            "less a put of the same strike is the forward. A digital option has the "
            "probability the slope of the smile gives.",
            "Four limits. Options of two expiries see two shares, equal today and "
            "close afterwards, so the netting between expiries is approximate; between "
            "options of one expiry it is exact. An American option is that of the "
            "mapped share, not the one its own implied volatility would give. A "
            "product written as a script reads the simulated share, with its one "
            "volatility: a barrier has no smile, though its price depends on it. And with "
            "a jump at default, a proxied volatility, or quotes that hold an arbitrage, "
            "the options are valued at the volatility of the simulation, and the warnings "
            "say so.",
            "The correlation of the share with the interest rate is a historical "
            "estimate — weekly changes of the five-year Treasury yield against "
            "weekly log returns of the share over three years — given with its 95 % "
            "confidence interval. The correlation of two shares is estimated the same "
            "way, on their weekly log returns; with several shares every correlation "
            "is taken on the weeks all the series have, so that together they are "
            "those of one sample. The dividend yield is the stored trailing yield, "
            "held constant.",
            "The shares stand next to swaps, European swaptions, and trades in euros "
            "or on the exchange rate. "
            "Products with a choice to make other than an American option (a chooser, "
            "an option on an option), products on several shares, products on a "
            "share that is not in dollars and trades on a share whose market is not "
            "stored are left out, and the "
            "warnings say so. As with two currencies: on the CPU, under the pricing "
            "measure, with the margin modelled by regression.",
        ],
    ),
]


_JUMP_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "A jump at the counterparty's default",
        [
            "Under a collateral agreement the exposure is what the netting set gains "
            "in ten days, not what it is worth, and it is no larger where the value "
            "is high: a default probability that rises with the value changes almost "
            "nothing. The wrong-way risk of a collateralised position is a move "
            "caused by the default itself: the currency of the counterparty's "
            "country, or a share tied to it, falls as it defaults.",
            "Here, when the counterparty defaults, the exchange rate or the share is "
            "multiplied by 1 + J right after the last margin call. The close-out "
            "value is the netting set revalued at that price, against the collateral "
            "called before; so are the cash flows of the margin period that were not "
            "exchanged. Only the counterparty's default is concerned: the bank's own "
            "moves no price.",
            "A price that falls at default has to earn more until then, or the "
            "forward would no longer be the market's: before the default its drift "
            "carries −J × the counterparty's hazard rate. That rate is a known "
            "function of time, so the correction is exact: the scenarios are "
            "multiplied by S(t)^J, S the survival curve. The DVA, "
            "read where the counterparty is alive, changes by that drift alone.",
            "J is a scenario. Quanto CDS spreads — the same name, protection paid in "
            "two currencies — would imply one: the hazard rates under the two "
            "currencies' measures are in the ratio 1 + J. No free source is stored. "
            "Two approximations: the volatility stays the one calibrated without a "
            "jump, although the jump would explain part of it, and options are "
            "valued at that volatility, without the smile, before the default as after. The exposure "
            "profile, the unilateral CVA, funding, margin and capital are without "
            "the jump; on request (wrong_way_everywhere) they are also given with "
            "it, beside them.",
            "Source: Brigo, Pede & Petrelli, Multi currency credit default swaps, "
            "arXiv:1512.07256, §1.4, for the drift and the ratio of the hazard rates.",
        ],
    ),
]


#: Tenor, in years, of the zero rate `wrong_way_rates` is quoted on. In a
#: one-factor model another one would only rescale the parameter.
RATE_LEVEL_TENOR = 5.0

_RATES_HAZARD_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "A hazard that follows the level of rates",
        [
            "A hazard that rises with the value of the netting set is wrong-way for "
            "whoever trades: a payer and a receiver swap both cost more. Here the "
            "counterparty's hazard follows the level of dollar rates instead: "
            "λ(t) = exp(a(t) + b × V(t) + c × R(t)), R the "
            f"{RATE_LEVEL_TENOR:g}-year zero rate of each scenario and b the "
            "parameter on the value, 0 unless it is asked for too. A name that "
            "suffers when rates rise is wrong-way for a payer swap and right-way "
            "for a receiver.",
            "a(t) is solved as for the dependence on the value, so that the "
            "counterparty's CDS keeps its market spread: what is known of rates "
            "today changes nothing, their dispersion does. The parameter is entered "
            "per percentage point: 0.5 multiplies the hazard by e^0.5 ≈ 1.65 where "
            "rates are one point higher. It is a scenario, not an estimate.",
            "With b = 0 each scenario has one survival probability whatever is "
            "traded, so that a trade's own CVA and its share of the netting set's "
            "rest on the same hazard. Under a collateral agreement the effect "
            "nearly disappears for swaps, not for options, whose value moves more "
            "in some scenarios than in others.",
        ],
    ),
]


def jump_explanation(jumps: Dict[str, float]) -> str:
    """What the scenario `jump_at_default` assumes, for the response."""
    moves = ", ".join(
        f"{name} {'loses' if j < 0 else 'gains'} {100.0 * abs(j):.3g} %"
        for name, j in jumps.items()
    )
    return (
        f"When the counterparty defaults, {moves}, after the last margin call. "
        "Until then the price drifts the other way, so that forwards stay the "
        "market's. A scenario, not an estimate."
    )


_FLOATING_SWAP_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "The floating cross-currency swap",
        [
            "The two parties exchange notionals, pay each other the floating rate of "
            "the currency they received, every quarter, and exchange the notionals "
            "back at maturity. The spread on the euro leg is the basis. An overnight "
            "rate is read as the rate of the quarter seen from its first day: the "
            "value is the same up to that day.",
            "With a notional reset, the dollar notional becomes the value of the euro "
            "one at the start of every quarter, and the difference is paid. The dollar "
            "leg is then a chain of three-month loans of an amount set by the exchange "
            "rate, each worth, before it starts, a formula of the scenario: nothing "
            "is regressed.",
            "The basis is set so that the swap is worth zero in this model. With one "
            "euro curve that is zero; with two, it is minus the gap between Euribor "
            "and €STR, which is not a cross-currency basis. The market's own "
            "cross-currency basis is in no free source, and is missing from the "
            "forward exchange rate too. The quarterly Euribor coupons are read on the "
            "curve of the traded swaps: the gap between three- and six-month Euribor "
            "is not modelled. The regulatory add-on treats the swap as a foreign-exchange "
            "trade up to its final exchange, whether its notional is reset or not.",
            "Source: Gregory, The xVA Challenge, 4th ed., Wiley, 2020, on "
            "mark-to-market cross-currency swaps.",
        ],
    ),
]


_TWO_CURVE_SECTIONS: List[Tuple[str, List[str]]] = [
    (
        "Two euro curves",
        [
            "Overnight swaps on €STR give the curve that discounts euros; the "
            "coupons are read on a second curve, built so that the traded Euribor "
            "swaps, discounted on €STR, are worth zero. The forward exchange rate "
            "uses the €STR curve. The volatility of each swaption trade and the "
            "euro rate model are computed on the same two curves.",
            "One rate is simulated: the gap between the two curves is the one of "
            "today at every date of the future. The risk of that gap is not in the "
            "exposure.",
            "Source: Henrard, Interest Rate Modelling in the Multi-Curve Framework, "
            "Palgrave Macmillan, 2014, on the deterministic basis.",
        ],
    ),
]


#: When the netting set holds both.
_EURO_AND_SHARE_SECTIONS = [
    (
        "The euro and the shares together",
        [
            "The exchange rate takes the first place among the prices simulated with "
            "the dollar rate, and the shares come after it. The trades in euros "
            "therefore keep the scenarios they would have without the shares. Each "
            "share is correlated with the dollar rate, the euro rate, the exchange "
            "rate and the other shares; the step between two dates is still drawn "
            "exactly, all of them being jointly Gaussian.",
            "Every correlation, those of the euro side included, is estimated on the "
            "weeks all the series have. Estimated on different weeks they could "
            "contradict each other. The volatility of the exchange rate in the model "
            "is calibrated with these correlations.",
            "What the netting does depends on them: euros bought and a share sold "
            "offset each other when the share follows the euro. The regulatory "
            "add-on of SA-CCR does not see it: it adds the asset classes up.",
        ],
    ),
]


#: What the delta of SIMM is a sensitivity to, by XvaRequest.simm_rates.
_SIMM_RATES = {
    "zero": "(SIMM asks for sensitivities to market rates; zero rates are used here.)",
    "market": "They are then taken to the market rates the methodology asks for: "
    "cash rates up to six months, par swap rates from one year on, on the curve of "
    "the scenario.",
}


def methodology(
    simm_version: str,
    simm_rates: str = "market",
    two_currencies: bool = False,
    equity: bool = False,
    jump: bool = False,
    term_structure: bool = False,
    issuers: bool = False,
    two_curves: bool = False,
    floating_swap: bool = False,
    rates_hazard: bool = False,
    real_world_currencies: bool = False,
) -> List[MethodologySection]:
    """`simm_version`, `simm_rates`: the version of ISDA SIMM the margins were
    computed under, and the rates its sensitivities are to."""
    sections = (
        _SECTIONS
        + (_TWO_CURRENCY_SECTIONS if two_currencies else [])
        + (_REAL_WORLD_CURRENCIES_SECTIONS if real_world_currencies else [])
        + (_TWO_CURVE_SECTIONS if two_curves else [])
        + (_FLOATING_SWAP_SECTIONS if floating_swap else [])
        + (_EQUITY_SECTIONS if equity else [])
        + (_EURO_AND_SHARE_SECTIONS if two_currencies and equity else [])
        + (_JUMP_SECTIONS if jump else [])
        + (_RATES_HAZARD_SECTIONS if rates_hazard else [])
        + (_TERM_STRUCTURE_SECTIONS if term_structure else [])
        + (_ISSUER_SECTIONS if issuers else [])
    )
    return [
        MethodologySection(
            title=t,
            paragraphs=[
                x.replace("{simm_version}", simm_version).replace(
                    "{simm_rates}", _SIMM_RATES[simm_rates]
                )
                for x in p
            ],
        )
        for t, p in sections
        # "Named issuers" says what holds then, the rating's curve included.
        if not (issuers and t == "Credit curves")
    ]


#: The move of the netting set's value the explanations are written for, as a
#: share of the reference notional.
_WRONG_WAY_MOVE = 0.05


def _hazard_change(b: float) -> str:
    """What `wrong_way_risk` = b does to the hazard rate when the netting set
    gains _WRONG_WAY_MOVE of the reference notional: exp(b × move)."""
    factor = math.exp(b * _WRONG_WAY_MOVE)
    if factor >= 2.0:
        return f"is multiplied by {factor:.1f}"
    if factor >= 1.0:
        return f"rises by {100.0 * (factor - 1.0):.0f} %"
    return f"falls by {100.0 * (1.0 - factor):.0f} %"


def wrong_way_scenarios() -> List[Tuple[str, str, float, str]]:
    """(id, label, wrong_way_risk, explanation): the scenarios the page offers
    instead of a number to type. The parameter has no market quote, and the
    credit curves here are rating proxies, on which it could not be estimated:
    it is a scenario, and each one says what it assumes."""
    move = f"{100.0 * _WRONG_WAY_MOVE:.0f} % of the reference notional"
    closing = (
        " The survival curve of the market is kept: default probability moves "
        "between scenarios, none is created. A scenario, not an estimate "
        "(Hull & White, 2012)."
    )
    return [
        (
            "independent",
            "Independent",
            0.0,
            "The counterparty's default has nothing to do with what it owes: the "
            "standard CVA, and the reference the other scenarios are read against.",
        ),
        (
            "wrong_way",
            "Wrong-way",
            10.0,
            "The counterparty defaults more often when it owes more: its hazard "
            f"rate {_hazard_change(10.0)} in a scenario where the netting set is "
            f"worth {move} more, and {_hazard_change(-10.0)} where it is worth "
            "that much less." + closing,
        ),
        (
            "strong_wrong_way",
            "Strong wrong-way",
            20.0,
            "The same dependence, twice as strong: the hazard rate "
            f"{_hazard_change(20.0)} where the netting set is worth {move} more."
            + closing,
        ),
        (
            "right_way",
            "Right-way",
            -10.0,
            "The counterparty defaults less often when it owes more — it is hedging "
            f"its own business with the trade: its hazard rate {_hazard_change(-10.0)} "
            f"where the netting set is worth {move} more." + closing,
        ),
    ]


def portfolios() -> List[Tuple[str, str, str]]:
    return [(pid, label, lesson) for pid, (label, lesson, _) in PORTFOLIOS.items()]


__all__ = [
    "compute",
    "compute_sensitivities",
    "market_inputs",
    "methodology",
    "portfolios",
    "wrong_way_scenarios",
    "PORTFOLIOS",
    "RATINGS",
    "XvaInputError",
    "XvaUnavailable",
]
