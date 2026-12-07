# Published oracles cover most products, not all

Almost every product and model in quant-modeling has a closed form, an exact semi-analytic price, or an identity that ties it to a better-tested engine. These references are concentrated in about 80 high-priority papers and books, out of roughly 250 catalogued below. Three sources supply most of the ready-to-use numbers: Haug's *Complete Guide to Option Pricing Formulas* (as transcribed page by page in the QuantLib test suite), Alan Lewis's 18-digit Heston reference prices, and the BENCHOP / BENCHOP-SLV problem sets. The most useful tests do not compare against a printed number at all. They are identities between two outputs of our own code, and each has a paper behind it: in + out = vanilla, American put-call symmetry (McDonald-Schroder), Heston with ξ→0 equals Black-Scholes with the integrated variance, Hull-White mixing at ρ = 0, the Gyöngy/Dupire round trip, Margrabe as the K = 0 limit of every spread approximation, Jamshidian's decomposition, and the Brigo-Masetti swaption strip for the CVA of a swap. Several numbers need a warning before they go into the golden corpus. Some are QuantLib-internal regression values with no independent source: Himalaya, Everest, Bermudan swaptions, cached caps, swaptions and CDS, and Heston FD barriers. Haug printed two digital values and part of his Merton jump table wrongly. Four DOIs in the research notes were wrong and are corrected here. Three areas have no citable reference value: mountain ranges, autocallables and Phoenix notes, and correlation swaps. Discrete cash dividends need a fine PDE reference cross-checked against Healy's basket reduction. The report has four parts: what to ingest, which identities to test where, which numbers to hard-code with which tolerance, and where no published oracle exists.

Two conventions apply throughout. **Priority**: *high* means the reference gives exact golden values, or a key degenerate identity, for a product or model the library already has. *Medium* means it gives an approximation, a bound or a tolerance-band check, or it concerns a lot that is not yet built. *Low* means background reading. **Access**: *free* means a legitimate open copy exists (author page, arXiv, SSRN, institutional repository). *Third-party* means a copy exists on a course or vendor page whose authorisation is unknown, so prefer the paid link for ingestion. *Paid* means only the DOI, publisher or ISBN page is given. Citation details follow `link_verification.md` (Crossref, arXiv and Open Library checks of 2026-12-05) wherever it corrects the topic notes. Items it could not confirm keep its **still unverified** flag. Scribd, typeset.io and similar mirrors are deliberately not linked.

## Eighty high-priority references, grouped into sixteen ingestion lots

The knowledge base already holds a substantial part of the relevant literature, so none of the following appears in the lists below. On American options and Monte Carlo it has Andersen-Lake-Offengenden "High Performance American Option Pricing", Longstaff-Schwartz 2001 and Hull 11e. On Heston it has Andersen's QE scheme, Broadie-Kaya, the *robust* and *stable* COS variants (but not the original 2008 COS paper), Elices 2008 on time-dependent Heston, Guterding-Boenkost on window barriers, and Janek et al. "FX Smile in the Heston Model". On SABR and rough volatility it has Choi-Wu's equivalent CEV volatility of SABR and the rough Bergomi set (Bayer-Friz-Gatheral, hybrid scheme, Turbocharging, Markovian approximation, sparse grids/QMC, MLMC for VIX). On local and stochastic-local volatility it has Guyon-Henry-Labordère, the LSV survey, the SLV inverse-problem paper, SVI/SSVI and In 't Hout-Foulon ADI. On multi-asset and volatility products it has Bernard-Cui on discrete variance swaps, Lux-Papapantoleon on Fréchet bounds, basket payoff smoothing, spread options under stochastic correlation and two-asset Merton operator splitting. On numerics it has Reisinger-Whitley on the Crank-Nicolson time change and the Modified Craig-Sneyd convergence papers. On rates hybrids it has Ametrano-Bianchetti and the Heston-Hull-White ADI, tree and MC papers. On xVA it has Green-Kenyon MVA and "CVA and vulnerable options in SV models". These can be cited directly in tests.

The tables group the references by area. Each row gives the full citation with corrections applied, the links (free copy first), access, priority and what the reference unlocks.

### Model-free identities, convergence orders and Greek identities

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Merton, R.C. (1973). "Theory of rational option pricing." *Bell J. Econ. Mgmt Sci.* 4(1), 141-183 | https://doi.org/10.2307/3003143 | Paid | High | Model-free bounds, strike convexity, American call = European when q = 0, degree-1 homogeneity, perpetual American put, down-and-out call, options under Gaussian rates, time-dependent parameters |
| Breeden, D.T. & Litzenberger, R.H. (1978). "Prices of state-contingent claims implicit in option prices." *J. Business* 51(4), 621-651 | https://doi.org/10.1086/296025 | Paid | Medium | Density = e^{rT}∂²C/∂K²; digital = −∂C/∂K |
| Carr, P. & Madan, D. (1998). "Towards a theory of volatility trading." In Jarrow (ed.), *Volatility*, Risk Books (pp. 417-427 **still unverified**); reprinted in *Option Pricing, Interest Rates and Risk Management*, CUP 2001, pp. 458-476 | https://doi.org/10.1017/CBO9780511569708.013 ; third-party copy https://www.next-finance.net/IMG/pdf/Towardsvoltrading.pdf | Paid (third-party copy) | High | Spanning formula; log-contract replication of the variance swap |
| Carr, P. & Madan, D.B. (2005). "A note on sufficient conditions for no arbitrage." *Finance Research Letters* 2(3), 125-130 | https://doi.org/10.1016/j.frl.2005.04.005 | Paid | Medium | Calendar, butterfly and vertical spread checks on a price grid |
| Davis, M.H.A. & Hobson, D.G. (2007). "The range of traded option prices." *Math. Finance* 17(1), 1-14 | https://doi.org/10.1111/j.1467-9965.2007.00291.x | Paid | Medium | Necessary and sufficient static no-arbitrage conditions |
| Roper, M. (2010). "Arbitrage free implied volatility surfaces." Univ. of Sydney preprint | https://maths.usyd.edu.au/u/pubs/publist/preprints/2010/roper-9.html (PDF via search only) | Free (partly verified) | Medium | Conditions on w(k,T) for the Dupire/SVI pipeline |
| Lee, R.W. (2004). "The moment formula for implied volatility at extreme strikes." *Math. Finance* 14(3), 469-480 | https://www.math.uchicago.edu/~rl/moment.pdf ; https://doi.org/10.1111/j.0960-1627.2004.00200.x | Free | Medium | Wing slope ≤ 2 and its link to moment explosion |
| Andersen, L. & Piterbarg, V. (2007). "Moment explosions in stochastic volatility models." *Finance Stoch.* 11(1), 29-50 | https://doi.org/10.2139/ssrn.559481 ; https://doi.org/10.1007/s00780-006-0011-7 | Free (SSRN) | Medium | Heston critical moment, which predicts the Lee slope |
| Hobson, D.G. (1998). "Robust hedging of the lookback option." *Finance Stoch.* 2(4), 329-347 | https://doi.org/10.1007/s007800050044 | Paid | Low | Model-free upper bound on a lookback, given the vanilla strip |
| Hobson, D., Laurence, P. & Wang, T.-H. (2005). "Static-arbitrage upper bounds for the prices of basket options." *Quant. Finance* 5(4), 329-342 (**DOI corrected**) | https://doi.org/10.1080/14697680500151392 | Paid | Medium | Comonotonic upper bound on basket and spread prices |
| Rogers, L.C.G. & Shi, Z. (1995). "The value of an Asian option." *J. Appl. Prob.* 32(4), 1077-1088 | https://doi.org/10.2307/3215221 | Paid | Medium | Arithmetic Asian lower bound with an error bound |
| McDonald, R. & Schroder, M. (1998). "A parity result for American options." *J. Comput. Finance* 1(3), 5-13 (**DOI corrected**) | https://doi.org/10.21314/JCF.1998.010 | Paid | High | C_A(S,K,r,q) = P_A(K,S,q,r): an exact oracle for the American engines, including the new `lcp.hpp` PDE path |
| Carr, P., Ellis, K. & Gupta, V. (1998). "Static hedging of exotic options." *J. Finance* 53(3), 1165-1190 | https://engineering.nyu.edu/sites/default/files/2019-03/Carr-static-hedging-of-exotic-options.pdf ; https://doi.org/10.1111/0022-1082.00048 | Free | High | Put-call symmetry; barriers replicated by vanillas when r = q |
| Carr, P. & Lee, R. (2009). "Put-call symmetry: extensions and applications." *Math. Finance* 19(4), 523-560 | https://engineering.nyu.edu/sites/default/files/2019-01/CarrMathematicalFinanceOct2009-a.pdf ; https://doi.org/10.1111/j.1467-9965.2009.00379.x | Free | High | Put-call symmetry under SV (ρ = 0), local vol and Lévy models; semi-static barrier replication |
| Bowie, J. & Carr, P. (1994). "Static simplicity." *Risk* 7(8) | risk.net archive (no DOI) | Paid, **still unverified** | Low | Same content as Carr-Ellis-Gupta |
| Derman, E., Ergener, D. & Kani, I. (1995). "Static options replication." *J. Derivatives* 2(4), 78-95 | https://doi.org/10.3905/jod.1995.407927 | Paid | Low | Barrier static replication that converges in the number of matching dates |
| Gyöngy, I. (1986). "Mimicking the one-dimensional marginal distributions of processes having an Itô differential." *Probab. Theory Relat. Fields* 71(4), 501-516 | https://doi.org/10.1007/BF00699039 | Paid | High | σ²_loc = E[σ²\|S]: the basis of the LV-vs-SV and SLV leverage tests |
| Brunick, G. & Shreve, S. (2013). "Mimicking an Itô process by a solution of a stochastic differential equation." *Ann. Appl. Prob.* 23(4), 1584-1628 | https://arxiv.org/abs/1011.0111 ; https://doi.org/10.1214/12-AAP881 | Free | Medium | Explains why LV ≠ SV on barriers and Asians |
| Hull, J. & White, A. (1987). "The pricing of options on assets with stochastic volatilities." *J. Finance* 42(2), 281-300 | https://doi.org/10.1111/j.1540-6261.1987.tb02568.x | Paid | High | ρ = 0 mixing formula C = E[BS(V̄)] |
| Romano, M. & Touzi, N. (1997). "Contingent claims and market completeness in a stochastic volatility model." *Math. Finance* 7(4), 399-412 | https://doi.org/10.1111/1467-9965.00038 | Paid | High | Conditional BS representation for ρ ≠ 0, and a conditional-MC oracle |
| Willard, G.A. (1997). "Calculating prices and sensitivities for path-independent derivatives securities in multifactor models." *J. Derivatives* 5(1), 45-61 | https://doi.org/10.3905/jod.1997.407982 | Paid | Medium | Conditional-MC (mixing) estimator with correlation |
| Renault, E. & Touzi, N. (1996). "Option hedging and implied volatilities in a stochastic volatility model." *Math. Finance* 6(3), 279-302 | https://doi.org/10.1111/j.1467-9965.1996.tb00117.x | Paid | Medium | Smile symmetric in ln(K/F) when ρ = 0 |
| Cox, J.C., Ross, S.A. & Rubinstein, M. (1979). "Option pricing: a simplified approach." *J. Financial Econ.* 7(3), 229-263 | https://doi.org/10.1016/0304-405X(79)90015-1 | Paid | Medium | Tree → BS at O(1/n) |
| Leisen, D.P.J. & Reimer, M. (1996). "Binomial models for option valuation – examining and improving convergence." *Appl. Math. Finance* 3(4), 319-346 | https://doi.org/10.1080/13504869600000015 | Paid | Medium | Second-order Leisen-Reimer tree at odd n |
| Broadie, M. & Detemple, J. (1996). "American option valuation: new bounds, approximations, and a comparison of existing methods." *Rev. Financial Stud.* 9(4), 1211-1250 | https://doi.org/10.1093/rfs/9.4.1211 | Paid | High | Standard American comparison grid; BBS/BBSR trees |
| Diener, F. & Diener, M. (2004). "Asymptotics of the price oscillations of a European call option in a tree model." *Math. Finance* 14(2), 271-293 | https://doi.org/10.1111/j.0960-1627.2004.00192.x | Paid | Low | Envelope of the CRR error |
| Joshi, M.S. (2009). "Achieving smooth asymptotics for the prices of European options in binomial trees." *Quant. Finance* 9(2), 171-176 (**DOI corrected**) | https://doi.org/10.2139/ssrn.928186 ; https://doi.org/10.1080/14697680802624955 | Free (SSRN) | Low | Trees amenable to Richardson extrapolation |
| Joshi, M.S. (2010). "Achieving higher order convergence for the prices of European options in binomial trees." *Math. Finance* 20(1), 89-103 | https://doi.org/10.2139/ssrn.976561 ; https://doi.org/10.1111/j.1467-9965.2009.00390.x | Free (SSRN) | Low | Higher-order trees |
| Rannacher, R. (1984). "Finite element solution of diffusion problems with irregular data." *Numer. Math.* 43(2), 309-327 | https://doi.org/10.1007/BF01390130 | Paid | Medium | Implicit start restores second order |
| Pooley, D.M., Vetzal, K.R. & Forsyth, P.A. (2003). "Convergence remedies for non-smooth payoffs in option pricing." *J. Comput. Finance* 6(4), 25-40 | https://cs.uwaterloo.ca/~paforsyt/report.pdf (2002 working version) ; https://doi.org/10.21314/JCF.2003.101 | Free | High | Digital and kink payoffs on the PDE: order 2 with Rannacher + payoff smoothing (WP 33 P1) |
| Giles, M.B. & Carter, R. (2006). "Convergence analysis of Crank-Nicolson and Rannacher time-marching." *J. Comput. Finance* 9(4), 89-112 | https://ora.ox.ac.uk/objects/uuid:06cd3a4b-1dff-4ef8-836c-3a01f7fc80fd ; https://doi.org/10.21314/jcf.2006.152 | Free | High | Order of value, delta and gamma under Rannacher (contested by Reisinger-Whitley, already in the kbase) |
| Forsyth, P.A. & Vetzal, K.R. (2002). "Quadratic convergence for valuing American options using a penalty method." *SIAM J. Sci. Comput.* 23(6), 2095-2122 | https://doi.org/10.1137/S1064827500382324 | Paid | Medium | Penalty / LCP American PDE at order 2 |
| Kloeden, P.E. & Platen, E. (1992). *Numerical Solution of Stochastic Differential Equations*. Springer | https://doi.org/10.1007/978-3-662-12616-5 | Paid | Low | Euler weak order 1 / strong order ½; Milstein strong order 1 |
| Talay, D. & Tubaro, L. (1990). "Expansion of the global error for numerical schemes solving stochastic differential equations." *Stoch. Anal. Appl.* 8(4), 483-509 | https://doi.org/10.1080/07362999008809220 | Paid | Medium | Weak-error expansion, which justifies Richardson-Romberg |
| Broadie, M., Glasserman, P. & Kou, S. (1997). "A continuity correction for discrete barrier options." *Math. Finance* 7(4), 325-349 | https://doi.org/10.1111/1467-9965.00035 | Paid | High | Shift H·exp(±0.5826·σ√Δt) |
| Howison, S. & Steinberg, M. (2005). Matched-asymptotics confirmation of the BGK correction | https://people.maths.ox.ac.uk/howison/papers/discbarrier.pdf | Free | Medium | Independent derivation of the same shift |
| Broadie, M., Glasserman, P. & Kou, S.G. (1999). "Connecting discrete and continuous path-dependent options." *Finance Stoch.* 3(1), 55-82 | https://doi.org/10.1007/s007800050052 | Paid | High | Lookback shift; lookback tables (pp. 70-74) |
| Beaglehole, D.R., Dybvig, P.H. & Zhou, G. (1997). "Going to extremes: correcting simulation bias in exotic option valuation." *Fin. Analysts J.* 53(1), 62-68 | https://doi.org/10.2469/faj.v53.n1.2057 | Paid | Medium | Brownian-bridge barrier MC; one reference value |
| Broadie, M. & Glasserman, P. (1996). "Estimating security price derivatives using simulation." *Mgmt Sci.* 42(2), 269-285 | https://doi.org/10.1287/mnsc.42.2.269 | Paid | Medium | Pathwise and likelihood-ratio Greeks, an independent check of AAD |
| Fournié, E., Lasry, J.-M., Lebuchoux, J., Lions, P.-L. & Touzi, N. (1999). "Applications of Malliavin calculus to Monte Carlo methods in finance." *Finance Stoch.* 3(4), 391-412 | https://doi.org/10.1007/s007800050068 | Paid | Medium | Malliavin weights for the Greeks of digitals and barriers |
| Giles, M. & Glasserman, P. (2006). "Smoking adjoints: fast Monte Carlo Greeks." *Risk*, Jan. 2006 | no DOI; no working URL found | Paid, **still unverified** | Low | Adjoint = forward pathwise, exactly |
| Reiss, O. & Wystup, U. (2001). "Computing option price sensitivities using homogeneity and other tricks." *J. Derivatives* 9(2), 41-53 (**DOI and title corrected**) | https://doi.org/10.3905/jod.2001.319174 | Paid | Medium | S·Δ + K·∂_K V = V; S²Γ = K²∂²_K V |
| Jäckel, P. (2015). "Let's be rational." *Wilmott* 2015(75), 40-53 | http://www.jaeckel.org/LetsBeRational.pdf ; https://doi.org/10.1002/wilm.10395 | Free | High | Machine-precision implied-vol round trip |
| Schachermayer, W. & Teichmann, J. (2008). "How close are the option pricing formulas of Bachelier and Black-Merton-Scholes?" *Math. Finance* 18(1), 155-170 | https://arxiv.org/pdf/0711.1272 | Free | Medium | ATM BS − Bachelier = O((σ√T)³) |

### Benchmark collections and reference books

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| von Sydow, L., Höök, L.J., Larsson, E. et al. (2015). "BENCHOP – The BENCHmarking project in Option Pricing." *Int. J. Comput. Math.* 92(12), 2361-2379 (the author list beyond the first three is unverified) | https://uu.diva-portal.org/smash/get/diva2:848689/FULLTEXT01.pdf ; problem sheet with reference values: https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/original/benchop.pdf ; https://doi.org/10.1080/00207160.2015.1072172 | Free | High | Reference values: BS European, American and barrier; discrete dividend; LV; Heston; Merton; two-asset spread |
| von Sydow, L., Milovanović, S., Larsson, E., In 't Hout, K. et al. (2019). "BENCHOP–SLV." *Int. J. Comput. Math.* 96(10), 1910-1923 | https://ir.cwi.nl/pub/28249/28249.pdf ; problem sheet https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/SLV/benchop_slv_0622.pdf ; https://doi.org/10.1080/00207160.2018.1544368 | Free (open access) | High | SABR-SLV and QLSV calls and double-no-touch: the only public SLV exotic benchmark |
| QuantLib test suite (`lballabio/QuantLib`, `test-suite/*.cpp`, master read 2026-12-05) | https://github.com/lballabio/QuantLib/tree/master/test-suite | Free (source code) | High | Machine-readable parameter rows with page citations. Pin a commit before ingesting |
| Haug, E.G. (2007, imprint Dec 2006). *The Complete Guide to Option Pricing Formulas*, 2nd ed. McGraw-Hill. ISBN 978-0-07-138997-6 | https://openlibrary.org/isbn/9780071389976 | Paid | High | Source of most page-referenced exotic values |
| Haug, E.G. (1997, often cited 1998). *The Complete Guide to Option Pricing Formulas*, 1st ed. McGraw-Hill. ISBN 978-0-7863-1240-5 | https://openlibrary.org/isbn/9780786312405 | Paid | High | The 1998 page references QuantLib uses (pp. 2-8, 24, 27, 37-40, 56-64, 72, 88-106) |
| Brigo, D. & Mercurio, F. (2006). *Interest Rate Models — Theory and Practice*, 2nd ed. Springer. ISBN 978-3-540-22149-4 | https://doi.org/10.1007/978-3-540-34604-3 ; two-curve chapter https://doi.org/10.1007/978-3-540-34604-3_14 | Paid | High | Equation-level source for Vasicek, CIR, HW, G2++, Jamshidian and cross-currency |
| Gregory, J. (2020). *The xVA Challenge*, 4th ed. Wiley. ISBN 978-1-119-50897-7 | https://doi.org/10.1002/9781119508991 | Paid | High | Exposure closed forms and CVA formulas (WP 23 follows it). Appendix numbering not verified |
| Glasserman, P. (2003). *Monte Carlo Methods in Financial Engineering*. Springer (Stochastic Modelling and Applied Probability 53) | https://doi.org/10.1007/978-0-387-21617-1 | Paid | Medium | American max-call values, p. 462 |
| Clewlow, L. & Strickland, C. (1998). *Implementing Derivatives Models*. Wiley. ISBN 978-0-471-96651-7 | https://openlibrary.org/isbn/9780471966517 | Paid | Medium | Asian MC tables, pp. 118-123 |
| Clewlow, L. & Strickland, C. (eds.) (1997). *Exotic Options: The State of the Art*. ISBN 978-0-412-63170-2 (partly verified) | https://blackwells.co.uk/bookshop/product/Exotic-Options-by-Les-Clewlow-Chris-Strickland/9780412631702 | Paid | Low | Levy's "Asian options" chapter |
| Lewis, A.L. (2000). *Option Valuation under Stochastic Volatility*. Finance Press. ISBN 978-0-9676372-0-4 | https://openlibrary.org/isbn/9780967637204 | Paid | Medium | Fundamental-transform Heston |
| Gatheral, J. (2006). *The Volatility Surface*. Wiley. ISBN 978-0-471-79251-2 | https://openlibrary.org/isbn/9780471792512 | Paid | Medium | Dupire in implied-variance form; local variance from SVI |
| Andersen, L. & Piterbarg, V. (2010). *Interest Rate Modeling*, 3 vols. Atlantic Financial Press. ISBNs 978-0-9844221-0-4 / -1-1 / -2-8 (volume mapping unverified) | https://openlibrary.org/isbn/9780984422104 | Paid | Medium | Gaussian/affine short-rate formulas; Heston control-variate integrand |
| Rouah, F.D. (2013). *The Heston Model and Its Extensions in Matlab and C#*. Wiley. ISBN 9781118548257 | https://oreilly.com/library/view/the-heston-model/9781118548257/chapter2.html | Paid | Low | Heston implementations (tables not extracted) |
| Zhang, P.G. (1998). *Exotic Options*, 2nd ed. World Scientific. ISBN 978-981-02-3482-9 | https://doi.org/10.1142/3800 | Paid | Low | Exotic closed forms |
| Kwok, Y.-K. (2008). *Mathematical Models of Financial Derivatives*, 2nd ed. Springer | https://doi.org/10.1007/978-3-540-68688-0 | Paid | Low | PDE derivations of exotic closed forms |
| Fusai, G. & Roncoroni, A. (2008). *Implementing Models in Quantitative Finance*. Springer | https://doi.org/10.1007/978-3-540-49959-6 | Paid | Low | Worked discrete-barrier and Asian tables |
| Wystup, U. *FX Options and Structured Products*, Wiley; 1st ed. 2006, 2nd ed. 2017 | https://doi.org/10.1002/9781118673355 ; https://doi.org/10.1002/9781119192183 | Paid | Medium | FX touches, barriers and quantos in FX quoting |
| Clark, I.J. (2011). *Foreign Exchange Option Pricing*. Wiley | https://doi.org/10.1002/9781119208679 | Paid | Low | FX conventions; local and stochastic vol in FX |
| Tavella, D. (2002). *Quantitative Methods in Derivatives Pricing*. Wiley. ISBN 978-0-471-39447-1 | https://openlibrary.org/isbn/9780471394471 | Paid | Low | One three-asset American max-call value |
| Bossu, S. (2014). *Advanced Equity Derivatives: Volatility and Correlation*. Wiley | https://doi.org/10.1002/9781118835364 | Paid | Low | Volatility, correlation and dispersion at book level |
| Overhaus, M. et al. (2007). *Equity Hybrid Derivatives*. Wiley | https://doi.org/10.1002/9781119201816 | Paid | Low | Mountain-range product descriptions (no verified numbers) |
| Lando, D. (2004). *Credit Risk Modeling*. Princeton UP | https://doi.org/10.1515/9781400829194 | Paid | Medium | Merton, Black-Cox, Leland and intensity models |
| O'Kane, D. (2008). *Modelling Single-name and Multi-name Credit Derivatives*. Wiley. ISBN 978-0-470-51928-8 | https://doi.org/10.1002/9781119201960 (ch. 3: https://doi.org/10.1002/9781119201960.ch3) | Paid | Medium | CDS legs, credit triangle, bootstrap |
| Brigo, D., Morini, M. & Pallavicini, A. (2013). *Counterparty Credit Risk, Collateral and Funding*. Wiley | https://doi.org/10.1002/9781118818589 | Paid | Low | xVA background |

### Equity single-asset: vanilla, American, discrete dividends

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Black, F. & Scholes, M. (1973). "The pricing of options and corporate liabilities." *J. Political Econ.* 81(3), 637-654 | https://doi.org/10.1086/260062 | Paid | High | BS closed form |
| Black, F. (1976). "The pricing of commodity contracts." *J. Financial Econ.* 3(1-2), 167-179 | https://doi.org/10.1016/0304-405X(76)90024-6 | Paid | High | Black-76 for futures, caplets, swaptions and commodities |
| Haug, E.G., Haug, J. & Lewis, A. (2003). "Back to basics: a new approach to the discrete dividend problem." *Wilmott* 2003(5), 37-47 | https://doi.org/10.1002/wilm.42820030514 | Paid | High | Exact single-dividend integral; biases of the escrowed and forward adjustments (PDE P1 lot) |
| Vellekoop, M.H. & Nieuwenhuis, J.W. (2006). "Efficient pricing of derivatives on assets with discrete dividends." *Appl. Math. Finance* 13(3), 265-284 | https://doi.org/10.1080/13504860600563077 | Paid | High | European and American cash-dividend benchmark tables (not transcribed) |
| Healy, J. (2021). "The pricing of vanilla options with cash dividends as a classic vanilla basket option problem." arXiv:2106.12971 | https://arxiv.org/abs/2106.12971 | Free | High | The spot-drop European is exactly a BS basket, so basket engines become dividend oracles |
| Le Floc'h, F. (2024). "Stochastic expansion for the pricing of Asian and basket options." arXiv:2402.17684 | https://arxiv.org/pdf/2402.17684 | Free | Medium | Cash-dividend comparisons via Healy's reduction |
| Bos, M. & Vandermark, S. (2002), "Finessing fixed dividends", *Risk*; Bos, Gairat & Shepeleva (2003), "Dealing with discrete dividends", *Risk*; Frishling, V. (2002), "A discrete question", *Risk* | https://www.risk.net/node/1530290 (Frishling) | Paid, **still unverified** | Low | Dividend vol/spot adjustments |
| Barone-Adesi, G. & Whaley, R.E. (1987). "Efficient analytic approximation of American option values." *J. Finance* 42(2), 301-320 | https://doi.org/10.2307/2328254 | Paid | Medium | Approximation values (Haug p. 24) |
| Bjerksund, P. & Stensland, G. (1993). "Closed-form approximation of American options." *Scand. J. Mgmt* 9 (Suppl.), S87-S99; and (2002) "Closed form valuation of American options", NHH DP 2002:9 | http://hdl.handle.net/11250/163705 ; https://doi.org/10.1016/0956-5221(93)90009-H | Free (2002) | Medium | Lower bound; Haug p. 27 values |
| Ju, N. & Zhong, R. (1999). "An approximate formula for pricing American options." *J. Derivatives* 7(2), 31-40 (**authors corrected**) | https://doi.org/10.3905/jod.1999.319140 | Paid | Medium | Exhibits 3 and 6 |
| Kim, I.J. (1990). "The analytic valuation of American options." *Rev. Financial Stud.* 3(4), 547-572 | https://doi.org/10.1093/rfs/3.4.547 | Paid | Medium | Early-exercise premium integral equation |
| Carr, P., Jarrow, R. & Myneni, R. (1992). "Alternative characterizations of American put options." *Math. Finance* 2(2), 87-106 | https://doi.org/10.1111/j.1467-9965.1992.tb00040.x | Paid | Medium | Same decomposition, used for the BENCHOP American references |
| Andersen, L. & Lake, M. (2021). "Fast American option pricing: the double-boundary case." *Wilmott* 2021(116), 30-41 | https://doi.org/10.1002/wilm.10969 | Paid | Medium | Negative-rate American with two boundaries |
| Ju, N. (1998). "Pricing an American option by approximating its early exercise boundary as a multipiece exponential function." *Rev. Financial Stud.* 11(3), 627-646 | https://doi.org/10.1093/rfs/11.3.627 | Paid | Medium | Benchmark tables on the Broadie-Detemple grid |
| Carr, P. (1998). "Randomization and the American put." *Rev. Financial Stud.* 11(3), 597-626 | https://doi.org/10.2139/ssrn.715 ; https://doi.org/10.1093/rfs/11.3.597 | Free (SSRN 1996) | Low | Canadization tables |
| McKean, H.P. (1965). "Appendix: a free boundary problem for the heat equation…" *Industrial Mgmt Rev.* 6(2), 32-39 | none | **Still unverified** | Low | Perpetual American (historical) |

### Barriers, digitals and lookbacks

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Rubinstein, M. & Reiner, E. (1991). "Breaking down the barriers." *Risk* 4(8); and "Unscrambling the binary code." *Risk* 4(9) | risk.net archive (no DOI) | Paid, **still unverified** | Medium | The 8 barrier and 28 binary-barrier formulas (values via Haug) |
| Kunitomo, N. & Ikeda, M. (1992). "Pricing options with curved boundaries." *Math. Finance* 2(4), 275-298 | https://doi.org/10.1111/j.1467-9965.1992.tb00033.x | Paid | High | Double-barrier series (Haug 2007 p. 156 values) |
| Geman, H. & Yor, M. (1996). "Pricing and hedging double-barrier options: a probabilistic approach." *Math. Finance* 6(4), 365-378 | https://doi.org/10.1111/j.1467-9965.1996.tb00122.x | Paid | Low | Laplace transform in maturity |
| Pelsser, A. (2000). "Pricing double barrier options using Laplace transforms." *Finance Stoch.* 4(1), 95-104 | https://doi.org/10.1007/s007800050005 | Paid | Medium | Double-barrier binaries |
| Heynen, R. & Kat, H. (1994). "Partial barrier options." *J. Financial Engineering* 3(3) (secondary sources disagree on the year and pages) | none | **Still unverified** | Low | Window barriers |
| Heynen, R. & Kat, H. (1995). "Lookback options with discrete and partial monitoring of the underlying price." *Appl. Math. Finance* 2(4), 273-284 | https://doi.org/10.1080/13504869500000014 | Paid | Medium | Partial and discrete lookbacks |
| Fusai, G., Abrahams, I.D. & Sgarra, C. (2006). "An exact analytical solution for discrete barrier options." *Finance Stoch.* 10(1), 1-26 | https://doi.org/10.1007/s00780-005-0170-y ; follow-up Green, Fusai & Abrahams (2010), free: https://openaccess.city.ac.uk/id/eprint/5994/ | Paid (follow-up free) | High | Exact discrete single-barrier prices: the oracle for `testBarrierMonitoring` |
| Fusai, G. & Recchioni, M.C. (2007). "Analysis of quadrature methods for pricing discrete barrier options." *J. Econ. Dyn. Control* 31(3), 826-860 | https://doi.org/10.1016/j.jedc.2006.03.002 | Paid | High | High-precision discrete single- and double-barrier tables |
| Petrella, G. & Kou, S. (2004). "Numerical pricing of discrete barrier and lookback options via Laplace transforms." *J. Comput. Finance* 8(1), 1-37 | https://doi.org/10.21314/JCF.2004.114 | Paid | Medium | Discrete barrier and lookback benchmarks |
| Gao, B., Huang, J.-Z. & Subrahmanyam, M. (2000). "The valuation of American barrier options using the decomposition technique." *J. Econ. Dyn. Control* 24(11-12), 1783-1827 | https://doi.org/10.2139/ssrn.736 ; https://doi.org/10.1016/S0165-1889(99)00093-7 | Free (SSRN 1997) | Medium | American up-and-out put, Tables 1-2 |
| Dai, M. & Kwok, Y.K. (2004). "Knock-in American options." *J. Futures Markets* 24(2), 179-192 | https://doi.org/10.1002/fut.10101 | Paid | Low | American down-and-in calls |
| Goldman, M.B., Sosin, H.B. & Gatto, M.A. (1979). "Path dependent options: 'buy at the low, sell at the high'." *J. Finance* 34(5), 1111-1127 | https://doi.org/10.2307/2327238 | Paid | High | Floating-strike lookback |
| Conze, A. & Viswanathan (1991). "Path dependent options: the case of lookback options." *J. Finance* 46(5), 1893-1907 | https://doi.org/10.2307/2328577 | Paid | High | Fixed-strike lookback |

### Asians, forward-starts, choosers, compounds, power options and autocallables

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Kemna, A.G.Z. & Vorst, A.C.F. (1990). "A pricing method for options based on average asset values." *J. Banking Finance* 14(1), 113-129 | https://doi.org/10.1016/0378-4266(90)90039-5 | Paid | High | Exact geometric Asian; control variate |
| Fu, M., Madan, D. & Wang, T. (1998). "Pricing continuous Asian options: a comparison of Monte Carlo and Laplace transform inversion methods." *J. Comput. Finance* 2(2), 49-74 | https://doi.org/10.21314/JCF.1998.024 | Paid | High | The 7 standard continuous-Asian test cases |
| Linetsky, V. (2004). "Spectral expansions for Asian (average price) options." *Oper. Res.* 52(6), 856-867 | https://doi.org/10.1287/opre.1040.0113 | Paid | High | High-precision values for those 7 cases (10-digit values unverified) |
| Willems, S. (2019). "Asian option pricing with orthogonal polynomials." *Quant. Finance* (forthcoming per arXiv) | https://arxiv.org/abs/1802.01307 | Free | High | Reprints Linetsky's values (Table 1) |
| Vecer, J. (2001). "A new PDE approach for pricing arithmetic average Asian options." *J. Comput. Finance* 4(4), 105-113 | https://doi.org/10.21314/JCF.2001.064 | Paid | High | 1D PDE for fixed and floating strikes, a natural fit for the WP 33 1D solver |
| Vecer, J. (2002). "Unified pricing of Asian options." *Risk* 15(6) | none | **Still unverified** | Low | Same |
| Turnbull, S.M. & Wakeman, L.M. (1991). "A quick algorithm for pricing European average options." *J. Financial Quant. Anal.* 26(3), 377-389 | https://doi.org/10.2307/2331213 | Paid | Medium | Haug Table 4-28 values; commodity APOs |
| Levy, E. (1992). "Pricing European average rate currency options." *J. Int. Money Finance* 11(5), 474-491 | https://doi.org/10.1016/0261-5606(92)90013-N | Paid | Medium | Two-moment lognormal (Asian and basket); Haug pp. 99-100 |
| Curran, M. (1994). "Valuing Asian and portfolio options by conditioning on the geometric mean price." *Mgmt Sci.* 40(12), 1705-1711 | https://doi.org/10.1287/mnsc.40.12.1705 | Paid | Medium | Conditioning lower bound for Asians and baskets |
| Geman, H. & Yor, M. (1993). "Bessel processes, Asian options, and perpetuities." *Math. Finance* 3(4), 349-375 | https://doi.org/10.1111/j.1467-9965.1993.tb00092.x | Paid | Low | Laplace transform |
| Zhang, J.E. (2001). "A semi-analytical method for pricing and hedging continuously sampled arithmetic average rate options." *J. Comput. Finance* 5(1), 59-79 | https://doi.org/10.21314/JCF.2001.060 | Paid | Medium | Low-vol Asian tables |
| Ju, N. (2002). "Pricing Asian and basket options via Taylor expansion." *J. Comput. Finance* 5(3), 79-103 | https://doi.org/10.21314/JCF.2002.088 | Paid | Medium | Asian and basket approximation tables |
| Dewynne, J. & Shaw, W. (2008). "Differential equations and asymptotic solutions for arithmetic Asian options." *Eur. J. Appl. Math.* 19(4), 353-391 | https://doi.org/10.1017/S095679250800750X | Paid | Low | Asymptotics |
| Lord, R. (2006). "Partially exact and bounded approximations for arithmetic Asian options." *J. Comput. Finance* 10(2), 1-52 | https://doi.org/10.2139/ssrn.678041 ; https://doi.org/10.21314/JCF.2006.144 | Free (SSRN) | Medium | Discrete arithmetic bounds |
| Černý, A. & Kyriakou, I. (2011). "An improved convolution algorithm for discretely sampled Asian options." *Quant. Finance* 11(3), 381-389 | https://doi.org/10.2139/ssrn.1323252 ; https://doi.org/10.1080/14697680903397667 | Free (SSRN) | Medium | High-precision discrete arithmetic values |
| Kim, B., Kim, J., Kim, J. & Wee, I.-S. (2016). "A recursive method for discretely monitored geometric Asian option prices." *Bull. Korean Math. Soc.* 53(3), 733-749 | https://doi.org/10.4134/BKMS.b150283 (open-access status unchecked) | Paid/OA | Medium | Heston discrete geometric Asian, Tables 1-3 |
| Henderson, V. & Wojakowski, R. (2002). "On the equivalence of floating- and fixed-strike Asian options." *J. Appl. Prob.* 39(2), 391-394 | https://doi.org/10.2139/ssrn.293967 ; https://doi.org/10.1017/S0021900200022592 | Free (SSRN) | Medium | Fixed/floating Asian symmetry |
| Thompson, G.W.P. (2002). "Fast narrow bounds on the value of Asian options." Judge Institute WP | none | **Still unverified** | Low | Tighter Asian bounds |
| Rubinstein, M. (1991). "Pay now, choose later" and "Options for the undecided." *Risk* | none | **Still unverified** | Low | Forward start and chooser (values via Haug) |
| Geske, R. (1979). "The valuation of compound options." *J. Financial Econ.* 7(1), 63-81 | https://doi.org/10.1016/0304-405X(79)90022-9 | Paid | Medium | Compound options |
| Heynen, R. & Kat, H. (1996). "Pricing and hedging power options." *Financial Engineering and the Japanese Markets* 3(3), 253-261 (**DOI found**) | https://doi.org/10.1007/BF02425804 | Paid | Medium | Power options: S^n lognormal with vol nσ |
| Deng, G., Mallett, J. & McCann, C. (2011). "Modeling autocallable structured products." *J. Derivatives & Hedge Funds* 17(4), 326-340 | https://doi.org/10.1057/jdhf.2011.25 | Paid | Medium | Decomposition of autocallables; the only citable autocall reference found (no tables) |

### Multi-asset: exchange, spread, rainbow, basket, mountain range

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Margrabe, W. (1978). "The value of an option to exchange one asset for another." *J. Finance* 33(1), 177-186 | https://doi.org/10.1111/j.1540-6261.1978.tb03397.x | Paid | High | Exact exchange option; K = 0 limit of every spread engine |
| Kirk, E. (1995). "Correlation in the energy markets." In *Managing Energy Price Risk*, Risk Publications/Enron, pp. 71-78 (pages from a secondary source) | none | Paid, partly verified | Medium | Kirk approximation; Haug pp. 59-60 values |
| Bjerksund, P. & Stensland, G. (2014). "Closed form spread option valuation." *Quant. Finance* 14(10), 1785-1794 | https://swoba.hhs.se/nhhfms/abs/nhhfms2006_020.htm ; https://doi.org/10.1080/14697688.2011.617775 | Free (NHH WP 2006) | High | Lower bound; exact at K = 0 |
| Abudurexiti, N., He, K., Hu, D. & Sayit, H. (2025). "A note on closed-form spread option valuation under log-normal models." *Quant. Finance* 25(1), 143-160 (**authors corrected**) | https://arxiv.org/abs/2109.05431 ; https://doi.org/10.1080/14697688.2024.2414761 | Free | Medium | Generalised BjS |
| Carmona, R. & Durrleman, V. (2003). "Pricing and hedging spread options." *SIAM Review* 45(4), 627-685 | https://carmona.princeton.edu/document/306 ; https://doi.org/10.1137/S0036144503424798 | Free | High | Prop. 5: four exactness limits; Bachelier spread formula |
| Li, M., Deng, S.-J. & Zhou, J. (2008). "Closed-form approximations for spread option prices and Greeks." *J. Derivatives* 15(3), 58-80 | https://mpra.ub.uni-muenchen.de/6994/1/MPRA_paper_6994.pdf ; https://doi.org/10.3905/jod.2008.702506 | Free | High | Most accurate closed form; digital-spread bounds |
| Li, M., Zhou, J. & Deng, S.-J. (2010). "Multi-asset spread option pricing and hedging." *Quant. Finance* 10(3), 305-324 | https://mpra.ub.uni-muenchen.de/8259/1/MPRA_paper_8259.pdf ; https://doi.org/10.1080/14697680802626323 | Free | High | N-asset benchmark sets |
| Dempster, M.A.H. & Hong, S.S.G. (2002). "Spread option valuation and the fast Fourier transform." In *Mathematical Finance — Bachelier Congress 2000*, Springer, 203-220 | https://doi.org/10.1007/978-3-662-12429-1_10 | Paid | Medium | FFT benchmark set |
| Hurd, T.R. & Zhou, Z. (2010). "A Fourier transform method for spread option pricing." *SIAM J. Financial Math.* 1(1), 142-157 | https://doi.org/10.1137/090750421 | Paid (arXiv id unchecked) | Medium | Reuses the Dempster-Hong set |
| Lo, C.-F. (2015). "Pricing spread options by the operator splitting method." *Wilmott* 2015, 64-67 | https://papers.ssrn.com/sol3/papers.cfm?abstract_id=2429696 ; https://doi.org/10.1002/wilm.10449 | Free (SSRN) | Medium | (110, 90) benchmark sets |
| Choi, J. (2018). "Sum of all Black-Scholes-Merton models: an efficient pricing method for spread, basket, and Asian options." *J. Futures Markets* 38(6), 627-644 | https://arxiv.org/abs/1805.03172 ; https://doi.org/10.1002/fut.21909 | Free | High | De facto high-precision oracle behind QuantLib's spread/basket benchmark set |
| Stulz, R. (1982). "Options on the minimum or the maximum of two risky assets." *J. Financial Econ.* 10(2), 161-185 | https://doi.org/10.1016/0304-405X(82)90011-3 | Paid | High | Exact two-asset rainbow |
| Johnson, H. (1987). "Options on the maximum or the minimum of several assets." *J. Financial Quant. Anal.* 22(3), 277- (end page unverified) | https://doi.org/10.2307/2330963 | Paid | Medium | n-asset rainbow via multivariate normal |
| Boyle, P. & Tse, Y.K. (1990). "An algorithm for computing values of options on the maximum or minimum of several assets." *J. Financial Quant. Anal.* 25(2), 215-227 | https://doi.org/10.2307/2330825 | Paid | Low | n-asset algorithm |
| Ouwehand, P. & West, G. (2006). "Pricing rainbow options." *Wilmott* 2006(5), 74-80 | https://wilmott.com/?p=1161 | Paid, **still unverified** | Medium | Best-of-3 and worst-of-3 by change of numéraire |
| Rubinstein, M. "Somewhere over the rainbow." *Risk* (1991 or 1994) | none | **Still unverified** | Low | Rainbow catalogue |
| Barraquand, J. & Martineau, D. (1995). "Numerical valuation of high dimensional multivariate American securities." *J. Financial Quant. Anal.* 30(3), 383-405 | https://doi.org/10.2307/2331347 | Paid | Medium | Three-asset max-call, Tables 2-3 |
| Gentle, D. (1993). "Basket weaving." *Risk* 6(6) | none | **Still unverified** | Low | Geometric proxy |
| Milevsky, M. & Posner, S. (1998). "A closed-form approximation for valuing basket options." *J. Derivatives* 5(4), 54-61 | https://doi.org/10.3905/jod.1998.408005 | Paid | High | 7-asset benchmark |
| Deelstra, G., Liinev, J. & Vanmaele, M. (2004). "Pricing of arithmetic basket options by conditioning." *Insurance Math. Econ.* 34(1), 55-77 | https://griselda.deelstra.web.ulb.be/publications/DLV.pdf ; https://doi.org/10.1016/j.insmatheco.2003.11.002 | Free | High | Lower and comonotonic upper bounds, which collapse at ρ = 1 |
| Brigo, D., Mercurio, F., Rapisarda, F. & Scotti, R. (2004). "Approximated moment-matching dynamics for basket-options pricing." *Quant. Finance* 4(1), 1-16 | https://www.ma.imperial.ac.uk/~dbrigo/basketkli.pdf ; https://doi.org/10.1088/1469-7688/4/1/001 | Free | Medium | Moment-matching variants |
| Krekel, M., de Kock, J., Korn, R. & Man, T.-K. (2004). "An analysis of pricing methods for basket options." *Wilmott* 2004(3), 82-89 | https://doi.org/10.1002/wilm.42820040318 | Paid | High | Standard 4-asset test case |
| Bae, K., Kang, J. & Kim, H.-S. (2011). "Pricing basket and Asian options under the jump-diffusion process." *J. Futures Markets* 31(9), 830-854 | https://doi.org/10.1002/fut.20508 | Paid | Low | Basket under Merton/Kou |
| Quessette, R. (2002). "New products, new risks." *Risk* | https://www.risk.net/topics/vega?page=3 (listing only) | **Still unverified** | Low | Mountain-range description; no numbers |

### Quanto and FX

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Garman, M.B. & Kohlhagen, S.W. (1983). "Foreign currency option values." *J. Int. Money Finance* 2(3), 231-237 | https://doi.org/10.1016/s0261-5606(83)80001-1 | Paid | High | GK = BS(q = r_f) |
| Grabbe, J.O. (1983). "The pricing of call and put options on foreign exchange." *J. Int. Money Finance* 2(3), 239-253 | https://doi.org/10.1016/s0261-5606(83)80002-3 | Paid | Medium | FX option with stochastic bonds; reduces to GK |
| Amin, K.I. & Jarrow, R.A. (1991). "Pricing foreign currency options under stochastic interest rates." *J. Int. Money Finance* 10(3), 310-329 | https://doi.org/10.1016/0261-5606(91)90013-A | Paid | High | Closed-form FX option under two-currency Gaussian rates (the `xva_fx` model) |
| Reiswich, D. & Wystup, U. (2012). "FX volatility smile construction." *Wilmott* 2012(60), 58-69 (CPQF WP 20, 2009) | https://www.econstor.eu/bitstream/10419/40186/1/613825101.pdf ; https://doi.org/10.1002/wilm.10132 | Free | High | Delta and ATM conventions; RR/BF; Malz formula |
| Reiswich, D. & Wystup, U. (2010). "A guide to FX options quoting conventions." *J. Derivatives* 18(2), 58-68 | https://doi.org/10.3905/jod.2010.18.2.058 | Paid | Medium | Closed forms for every delta type and the strike-from-delta inversions |
| Castagna, A. & Mercurio, F. (2007). "The vanna-volga method for implied volatilities." *Risk*, Jan. 2007 | https://www.risk.net/risk-magazine/technical-paper/1506580/the-vanna-volga-method-implied-volatilities | Paid | Medium | VV reproduces the three pillars exactly |
| Bossens, F., Rayée, G., Skantzos, N.S. & Deelstra, G. (2010). "Vanna-volga methods applied to FX derivatives: from theory to market practice." *IJTAF* 13(8), 1293-1324 | https://arxiv.org/abs/0904.1074 ; https://doi.org/10.1142/s0219024910006212 | Free | Medium | VV for first-generation exotics |
| Reiner, E. (1992). "Quanto mechanics." *Risk* 5(3) | https://forum.wilmott.com/viewtopic.php?p=467043 (citation only) | **Still unverified** | Medium | Quanto drift −ρσ_Sσ_X |
| Derman, E., Karasinski, P. & Wecker, J. (1990). GS QS note on guaranteed exchange-rate contracts | related blog https://emanuelderman.com/quantos-understanding-guaranteed-exchange-rate-contracts/ | **Still unverified** | Low | Quanto origin |
| Bates, D. (1988). Put-call symmetry origin | none | **Still unverified** | Low | Credited by Carr-Ellis-Gupta |
| Grzelak, L.A. & Oosterlee, C.W. (2012). "On cross-currency models with stochastic volatility and correlated interest rates." *Appl. Math. Finance* 19(1), 1-35 | https://ir.cwi.nl/pub/18789/18789D.pdf ; https://doi.org/10.1080/1350486X.2011.570492 | Free | Medium | FX-HHW semi-closed form; reduces to the Amin-Jarrow and GK limits |

### Volatility derivatives

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Demeterfi, K., Derman, E., Kamal, M. & Zou, J. (1999). "A guide to volatility and variance swaps." *J. Derivatives* 6(4), 9-32 (GS QS note, March 1999) | https://emanuelderman.com/wp-content/uploads/1999/02/gs-volatility_swaps.pdf ; https://doi.org/10.3905/jod.1999.319129 | Free | High | Log-contract replication; Tables 1-5 |
| Broadie, M. & Jain, A. (2008). "The effect of jumps and discrete sampling on volatility and variance swaps." *IJTAF* 11(8), 761-797 | https://doi.org/10.1142/S0219024908005032 | Paid | High | Discrete variance and vol strikes in BS, Heston, Merton and Bates |
| Jarrow, R., Kchia, Y., Larsson, M. & Protter, P. (2013). "Discretely sampled variance and volatility swaps versus their continuous approximations." *Finance Stoch.* 17(2), 305-324 | https://arxiv.org/abs/1103.1374 ; https://doi.org/10.1007/s00780-012-0183-2 | Free | Medium | Discrete → continuous convergence conditions |
| Carr, P. & Lee, R. (2008/2009). "Robust replication of volatility derivatives." Working paper, SSRN 1108429 (journal version **still unverified**) | https://www.ma.imperial.ac.uk/~ajacquie/IC_AMDP/IC_AMDP_Docs/Literature/Projects/CarrLee.pdf ; https://doi.org/10.2139/ssrn.1108429 | Free | High | Prop. 6.1 bound chain ATM IV ≤ VOL₀ ≤ √K_var |
| Carr, P. & Lee, R. (2009). "Volatility derivatives." *Annu. Rev. Financial Econ.* 1, 319-339 | https://papers.ssrn.com/abstract=1599422 ; https://doi.org/10.1146/annurev.financial.050808.114304 | Free (SSRN) | Medium | Survey and proofs |
| Carr, P., Lee, R. & Lorig, M. (2021). "Robust replication of volatility and hybrid derivatives on jump diffusions." *Math. Finance* 31, 1394-1422 | https://doi.org/10.1111/mafi.12327 | Paid | Low | Jump extension |
| Carr, P. & Wu, L. (2009). "Variance risk premiums." *Rev. Financial Stud.* 22(3), 1311-1341 | https://doi.org/10.2139/ssrn.577222 ; https://doi.org/10.1093/rfs/hhn038 | Free (SSRN) | Medium | Jump term in log-contract replication, with its error bound |
| Carr, P. & Wu, L. (2006). "A tale of two indices." *J. Derivatives* 13(3), 13-29 | https://doi.org/10.2139/ssrn.871729 ; https://doi.org/10.3905/jod.2006.616865 | Free (SSRN) | Low | VIX methodology |
| Swishchuk, A. (2004). "Modeling of variance and volatility swaps for financial markets with stochastic volatilities." *Wilmott*, Sept. 2004 | none | **Still unverified** | Medium | Heston variance swap closed form |
| Brockhaus, O. & Long, D. (2000). "Volatility swaps made simple." *Risk*, Jan. 2000 | https://www.risk.net/node/1530370 | Paid, partly verified | Medium | Convexity adjustment for the volatility swap |
| Jacquier, A. & Slaoui, S. (2010). "Variance dispersion and correlation swaps." SSRN 998924 (journal **still unverified**) | https://arxiv.org/abs/1004.0125 ; https://doi.org/10.2139/ssrn.998924 | Free | Medium | Implied-correlation identity; Bossu proxy |
| Bossu, S. (2005). "Arbitrage pricing of equity correlation swaps." JPMorgan report; and (2007) Dresdner Kleinwort WP | none legitimate | **Still unverified** | Low | Toy-model correlation swap |
| Draijer, M. "Valuation and hedging of correlation swaps." TU Delft MSc thesis | https://repository.tudelft.nl/record/uuid:a43d3aa4-e824-4145-aa18-3759be4f218a | Free | Low | PDE for the correlation swap |
| Gebresilassie, S., Gebreslasie, M. & Lin, M. (2025). "Pricing generalized dispersion swap for multi-asset stochastic volatility models." arXiv:2510.20047 | https://arxiv.org/abs/2510.20047 | Free | Low | Recent dispersion pricing (content unverified) |

### Heston and stochastic-volatility mixing

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Heston, S.L. (1993). "A closed-form solution for options with stochastic volatility with applications to bond and currency options." *Rev. Financial Stud.* 6(2), 327-343 | https://doi.org/10.1093/rfs/6.2.327 | Paid | High | Heston closed form; P2 = the digital |
| Albrecher, H., Mayer, P., Schoutens, W. & Tistaert, J. (2007). "The little Heston trap." *Wilmott* 2007(1), 83-92 (no Crossref DOI) | https://serval.unil.ch/fr/notice/serval:BIB_7042C88010EE ; course copy https://www.ma.imperial.ac.uk/~ajacquie/IC_Num_Methods/IC_Num_Methods_Docs/Literature/HestonTrap.pdf | Free | High | Continuous characteristic-function form |
| Kahl, C. & Jäckel, P. (2005). "Not-so-complex logarithms in the Heston model." *Wilmott* (no DOI) | http://www.jaeckel.org/NotSoComplexLogarithmsInTheHestonModel.pdf | Free | High | Stress case 4.95212 |
| Lord, R. & Kahl, C. (2010). "Complex logarithms in Heston-like models." *Math. Finance* 20(4), 671-694 | https://doi.org/10.2139/ssrn.1105998 ; https://doi.org/10.1111/j.1467-9965.2010.00416.x | Free (SSRN) | Medium | Branch-continuity proof; companion TI 2006-065/2 free at https://core.ac.uk/download/19187526.pdf |
| Lewis, A.L. (2001). "A simple option formula for general jump-diffusion and other exponential Lévy processes." SSRN 282110 | https://doi.org/10.2139/ssrn.282110 | Free | High | The formula behind the 18-digit reference prices |
| Carr, P. & Madan, D. (1999). "Option valuation using the fast Fourier transform." *J. Comput. Finance* 2(4), 61-73 | https://doi.org/10.21314/JCF.1999.043 | Paid | Medium | FFT cross-check |
| Fang, F. & Oosterlee, C.W. (2008). "A novel pricing method for European options based on Fourier-cosine series expansions." *SIAM J. Sci. Comput.* 31(2), 826-848 (the original COS paper is **not** in the kbase) | https://ir.cwi.nl/pub/13283/13283D.pdf ; https://mpra.ub.uni-muenchen.de/7700/1/MPRA_paper_7700.pdf ; https://doi.org/10.1137/080718061 | Free | High | Heston, VG and digital reference values |
| Mikhailov, S. & Nögel, U. (2003). "Heston's stochastic volatility model: implementation, calibration and some extensions." *Wilmott*, July 2003 | third-party copy https://www.maths.univ-evry.fr/pages_perso/crepey/Finance/051111_mikh%20heston.pdf | Third-party | Medium | Piecewise-constant Heston, equal pieces = constant |
| Crisóstomo, R. (2015). "An analysis of the Heston stochastic volatility model." CNMV WP 58; arXiv:1502.02963 | https://arxiv.org/abs/1502.02963 | Free | Low | Implementation review |
| Schoutens, W., Simons, E. & Tistaert, J. (2004). "A perfect calibration! Now what?" *Wilmott* 2004(2), 66-78 | https://doi.org/10.1002/wilm.42820040216 | Paid | Medium | Exotic dispersion across calibrated models (model-risk check) |

### Jumps

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Merton, R.C. (1976). "Option pricing when underlying stock returns are discontinuous." *J. Financial Econ.* 3(1-2), 125-144 | https://doi.org/10.1016/0304-405X(76)90022-2 | Paid | High | Poisson-weighted BS series |
| Bates, D.S. (1996). "Jumps and stochastic volatility: exchange rate processes implicit in Deutsche Mark options." *Rev. Financial Stud.* 9(1), 69-107 | https://doi.org/10.1093/rfs/9.1.69 | Paid | High | Heston × jump characteristic function |
| Kou, S.G. (2002). "A jump-diffusion model for option pricing." *Mgmt Sci.* 48(8), 1086-1101 | https://doi.org/10.1287/mnsc.48.8.1086.166 | Paid | High | Closed-form European (Hh functions) |
| Kou, S.G. & Wang, H. (2004). "Option pricing under a double exponential jump diffusion model." *Mgmt Sci.* 50(9), 1178-1192 | https://doi.org/10.1287/mnsc.1030.0163 ; related free paper https://www.dam.brown.edu/people/huiwang/research/kou_wang_jump.pdf | Paid (related paper free) | Medium | Barrier and lookback Laplace transforms |
| Kou, Petrella & Wang, path-dependent options via Laplace transforms, *Kyoto Econ. Rev.* | https://repository.kulib.kyoto-u.ac.jp/dspace/bitstream/2433/24837/1/74.1.pdf | Free | Low | Same |
| Sepp, A. "Pricing European-style options under jump diffusion processes with stochastic volatility: applications of Fourier transform." SSRN 1412333; possibly Kangro, Pärna & Sepp (2004), *Acta Comment. Univ. Tartu. Math.* 8, 123-133 | https://doi.org/10.2139/ssrn.1412333 ; https://doi.org/10.12697/acutm.2004.08.08 | Free, partly verified | Low | DAX calibration data set |

### SABR, CEV, Bachelier and rough Bergomi

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Hagan, P., Kumar, D., Lesniewski, A. & Woodward, D. (2002). "Managing smile risk." *Wilmott*, Sept. 2002 (pp. 84-108 per citing papers) | https://wilmott.com/?p=3482 ; third-party copy https://www.maths.univ-evry.fr/pages_perso/crepey/Finance/SABR.pdf | Paid (third-party copy) | High | SABR expansion and its β/ν limits |
| Obłój, J. (2008). "Fine-tune your smile: correction to Hagan et al." arXiv:0708.0998 | https://arxiv.org/abs/0708.0998 | Free | Medium | β → 1 consistency |
| Paulot, L. (2015). "Asymptotic implied volatility at the second order with application to the SABR model." In *Large Deviations and Asymptotic Methods in Finance*, Springer, 37-69 | https://arxiv.org/abs/0906.0658 ; https://doi.org/10.1007/978-3-319-11605-1_2 | Free | Medium | Second-order expansion |
| Antonov, A. & Spector, M. (2012). "Advanced analytics for the SABR model." SSRN 2026350 | https://doi.org/10.2139/ssrn.2026350 | Free | High | Exact ρ = 0 and β = 0 SABR prices |
| Antonov, A., Konikov, M. & Spector, M. (2013). "SABR spreads its wings." *Risk*, Aug. 2013 | https://www.risk.net/2284866 ; vendor reprint https://www.numerix.com/sites/default/files/file/2026-05/Numerix_Risk_Research_SABR_Spreads_Its_Wings.pdf | Paid (vendor reprint) | High | Exact ρ = 0 price; mimicking model for ρ ≠ 0 |
| Choi, J., Liu, C. & Seo, B.K. (2019). "Hyperbolic normal stochastic volatility model." *J. Futures Markets* 39(2), 186-204 | https://arxiv.org/abs/1809.04035 ; https://doi.org/10.1002/fut.21967 | Free | Medium | Closed-form normal SV that contains normal SABR |
| Cox, J.C. (1996). "The constant elasticity of variance option pricing model." *J. Portfolio Mgmt* 23(5), 15-17 (**issue corrected**) | https://doi.org/10.3905/jpm.1996.015 | Paid | Medium | CEV |
| Schroder, M. (1989). "Computing the constant elasticity of variance option pricing formula." *J. Finance* 44(1), 211-219 | https://doi.org/10.1111/j.1540-6261.1989.tb02414.x | Paid | High | CEV via non-central χ²: the ν → 0 SABR oracle |
| Choi, J., Kwak, M., Tee, C.W. & Wang, Y. (2022). "A Black-Scholes user's guide to the Bachelier model." *J. Futures Markets* 42(5), 959-980 (DOI from arXiv metadata) | https://arxiv.org/abs/2104.08686 ; https://doi.org/10.1002/fut.22315 | Free | Medium | Bachelier price, Greeks and normal-vol inversion |
| Bergomi, L. (2005). "Smile dynamics II." *Risk* 18(10), 67-73 (issue and pages from a secondary source) | https://doi.org/10.2139/ssrn.1493302 ; https://www.risk.net/derivatives/equity-derivatives/1500225/smile-dynamics-ii | Free (SSRN) | Medium | The k → 0 and H = ½ limit of rough Bergomi |
| Gassiat, P. (2019). "On the martingale property in the rough Bergomi model." *Electron. Commun. Probab.* 24 | https://doi.org/10.1214/19-ECP239 | Free (OA) | Medium | When S is a true martingale (governs the put-call parity test) |

### Local volatility and SLV

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Dupire, B. (1994). "Pricing with a smile." *Risk*, Jan. 1994 (7(1) 18-20 unconfirmed) | https://www.risk.net/derivatives/equity-derivatives/1500211/pricing-with-a-smile | Paid | High | Dupire formula: flat in → flat out; round trip |
| Derman, E. & Kani, I. (1994). "Riding on a smile." *Risk* 7(2) | none | **Still unverified** | Low | Implied tree |
| Lipton, A. (2002). "The vol smile problem." *Risk* | https://www.risk.net/derivatives/equity-derivatives/1530435/vol-smile-problem | Paid, partly verified | Medium | SLV origin |
| Ren, Y., Madan, D. & Qian, M.Q. (2007). "Calibrating and pricing with embedded local volatility models." *Risk* 20(9), 138-143 | https://www.risk.net/node/1500232 ; course copy https://staff.fnwi.uva.nl/a.khedher/winterschool/16RenMadanQian.pdf | Paid (third-party copy) | High | Forward-Kolmogorov calibration of the leverage function (the #432 method) |
| van der Stoep, A.W., Grzelak, L.A. & Oosterlee, C.W. (2014). "The Heston stochastic-local volatility model: efficient Monte Carlo simulation." *IJTAF* 17(7), 1450045 | https://ir.cwi.nl/pub/22747 ; https://doi.org/10.1142/S0219024914500459 | Free | Medium | Binning conditional expectation; L ≈ 1 when Heston fits |

### Rates, short-rate models and hybrids

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Vasicek, O. (1977). "An equilibrium characterization of the term structure." *J. Financial Econ.* 5(2), 177-188 | https://doi.org/10.1016/0304-405X(77)90016-2 | Paid | High | ZCB closed form |
| Cox, J.C., Ingersoll, J.E. & Ross, S.A. (1985). "A theory of the term structure of interest rates." *Econometrica* 53(2), 385- (end page 407 unconfirmed) | https://doi.org/10.2307/1911242 | Paid | High | CIR ZCB and bond option; CIR survival probability |
| Jamshidian, F. (1989). "An exact bond option formula." *J. Finance* 44(1), 205-209 | https://doi.org/10.1111/j.1540-6261.1989.tb02413.x | Paid | High | ZCB option; coupon-bond decomposition at r* |
| Hull, J. & White, A. (1990). "Pricing interest-rate-derivative securities." *Rev. Financial Stud.* 3(4), 573-592 | https://doi.org/10.1093/rfs/3.4.573 | Paid | High | Curve-fitted θ(t) reprices P(0,T) |
| Hull, J. & White, A. (1993). "One-factor interest-rate models and the valuation of interest-rate derivative securities." *J. Financial Quant. Anal.* 28(2), 235-254 | https://doi.org/10.2307/2331288 | Paid | Low | Background |
| Hull, J. & White, A. (1994). "Numerical procedures for implementing term structure models I: single-factor models." *J. Derivatives* 2(1), 7-16 | https://doi.org/10.3905/jod.1994.407902 | Paid | High | Trinomial tree construction (worked example to transcribe) |
| Hull, J. & White, A. (1994). "… II: two-factor models." *J. Derivatives* 2(2), 37-48 | https://doi.org/10.3905/jod.1994.407908 | Paid | Low | Two-factor trees |
| Hull, J. & White, A. (1996). "Using Hull-White interest rate trees." *J. Derivatives* 3(3), 26-36 | https://doi.org/10.3905/jod.1996.407949 | Paid | Medium | Tree implementation details |
| Ho, T.S.Y. & Lee, S.-B. (1986). "Term structure movements and pricing interest rate contingent claims." *J. Finance* 41(5), 1011-1029 | https://doi.org/10.1111/j.1540-6261.1986.tb02528.x | Paid | Medium | HW a → 0 limit |
| Black, F., Derman, E. & Toy, W. (1990). *Fin. Analysts J.* 46(1), 33-39; Black, F. & Karasinski, P. (1991). *Fin. Analysts J.* 47(4), 52-59 | https://doi.org/10.2469/faj.v46.n1.33 ; https://doi.org/10.2469/faj.v47.n4.52 | Paid | Low | Lognormal trees, no closed form |
| Heath, D., Jarrow, R. & Morton, A. (1992). "Bond pricing and the term structure of interest rates." *Econometrica* 60(1), 77-105 (**the DOI does resolve**) | https://doi.org/10.2307/2951677 | Paid | Medium | HJM framework |
| Henrard, M. (2003). "Explicit bond option formula in Heath-Jarrow-Morton one factor model." *IJTAF* 6(1), 57-72 | https://doi.org/10.2139/ssrn.434860 ; https://doi.org/10.1142/S0219024903001785 | Free (SSRN) | Medium | Jamshidian for separable HJM, with explicit delta |
| Henrard, M. (2009). "Efficient swaptions price in Hull-White one factor model." arXiv:0901.1776 | https://arxiv.org/abs/0901.1776 | Free | High | Exact HW swaption (Theorem 2), closed-form α_i |
| Schrager, D.F. & Pelsser, A.A.J. (2006). "Pricing swaptions and coupon bond options in affine term structure models." *Math. Finance* 16(4), 673-694 | https://doi.org/10.2139/ssrn.630402 ; https://doi.org/10.1111/j.1467-9965.2006.00289.x | Free (SSRN) | Medium | Approximation band against Jamshidian |
| Rabinovitch, R. (1989). "Pricing stock and bond options when the default-free rate is stochastic." *J. Financial Quant. Anal.* 24(4), 447-457 | https://doi.org/10.2307/2330978 | Paid | Medium | Equity option under Vasicek (BS + HW hybrid oracle) |
| Geman, H., El Karoui, N. & Rochet, J.-C. (1995). "Changes of numéraire, changes of probability measure and option pricing." *J. Appl. Prob.* 32(2), 443-458 | https://doi.org/10.2307/3215299 | Paid | Medium | Forward-measure and quanto derivations |
| Grzelak, L.A. & Oosterlee, C.W. (2011). "On the Heston model with stochastic interest rates." *SIAM J. Financial Math.* 2(1), 255-286 | https://mpra.ub.uni-muenchen.de/20620/1/MPRA_paper_20620.pdf ; https://doi.org/10.1137/090756119 | Free | Medium | HHW: η_r → 0 gives Heston; ξ → 0 gives BS + HW |
| Flesaker, B. (1993). "Arbitrage free pricing of interest rate futures and forward contracts." *J. Futures Markets* 13(1), 77-91 | https://doi.org/10.1002/fut.3990130108 | Paid | Medium | Gaussian futures convexity |
| Kirikos, G. & Novak, D. (1997). "Convexity conundrums." *Risk*, March 1997 | none | **Still unverified** | Low | Source of QuantLib's convexity values |
| Piterbarg, V. & Renedo, M. (2006). Eurodollar futures convexity adjustments in stochastic volatility models. *J. Comput. Finance* 9(3), 71-94 | https://doi.org/10.2139/ssrn.610223 ; https://doi.org/10.21314/JCF.2006.154 | Free (SSRN) | Low | SV convexity |
| Gurrieri, S., Nakabayashi, M. & Wong, T. (2009). "Calibration methods of Hull-White model." SSRN 1514192 | https://doi.org/10.2139/ssrn.1514192 ; course mirror https://people.kth.se/~aaurell/Teaching/SF2975_HT17/calibration-hull-white.pdf | Free (SSRN) | Medium | HW calibration reference |
| OpenGamma quantitative research notes ("Hull-White one factor model", "Swaption pricing", "In-arrears and payment delay", "My future is not convex", "Interest rate instruments and market conventions", "Bond pricing") | https://strata.opengamma.io/quant_research (e.g. https://quant.opengamma.io/Hull-White-One-Factor-Model-OpenGamma.pdf) | Free | Medium | Conventions, timing and convexity adjustments (contents not read) |
| AFMA "Interest rate derivative conventions" | https://afma.com.au/standards/market-conventions/Interest%20Rate%20Derivative%20Conventions.pdf | Free | Low | AUD conventions |

### Commodity

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Schwartz, E. & Smith, J.E. (2000). "Short-term variations and long-term dynamics in commodity prices." *Mgmt Sci.* 46(7), 893-911 | https://jimsmith.host.dartmouth.edu/wp-content/uploads/2022/04/Short-term_Long-term_Model.pdf ; https://doi.org/10.1287/mnsc.46.7.893.12034 | Free | High | Futures eq. (9); futures option §3.2; Gibson-Schwartz map (Table 1); ML parameters (Table 2). The library has `testSchwartzSmithSimModel` |
| Schwartz, E.S. (1997). "The stochastic behavior of commodity prices: implications for valuation and hedging." *J. Finance* 52(3), 923-973 | https://doi.org/10.1111/j.1540-6261.1997.tb02721.x | Paid | High | One-, two- and three-factor futures closed forms |
| Gibson, R. & Schwartz, E.S. (1990). "Stochastic convenience yield and the pricing of oil contingent claims." *J. Finance* 45(3), 959-976 | https://doi.org/10.1111/j.1540-6261.1990.tb05114.x | Paid | Medium | Equivalent to Schwartz-Smith |
| Miltersen, K.R. & Schwartz, E.S. (1998). "Pricing of options on commodity futures with stochastic term structures of convenience yields and interest rates." *J. Financial Quant. Anal.* 33(1), 33- (end page unconfirmed) | https://doi.org/10.2307/2331377 | Paid | Medium | Reduces to Black-76 |
| Clewlow, L. & Strickland, C. (2000). *Energy Derivatives: Pricing and Risk Management*. Lacima Group. ISBN 978-0-9538896-0-0 | https://openlibrary.org/isbn/9780953889600 | Paid | Medium | One-factor forward-curve model |
| Clewlow, L. & Strickland, C. (1999). "Valuing energy options in a one factor model fitted to forward prices." SSRN 160608 | https://doi.org/10.2139/ssrn.160608 | Free | Medium | Same, as a paper |
| Binkowski, K., He, P., Kordzakhia, N. & Shevchenko, P. (2019). "On the parameter estimation in the Schwartz-Smith's two-factor model." CCIS 1150 (**authors corrected**) | https://arxiv.org/abs/2108.01881 | Free | Low | Further parameter sets |

### Credit

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Merton, R.C. (1974). "On the pricing of corporate debt: the risk structure of interest rates." *J. Finance* 29(2), 449-470 | https://doi.org/10.1111/j.1540-6261.1974.tb03058.x | Paid | High | Structural debt and spread (`testMertonStructural`) |
| Black, F. & Cox, J.C. (1976). "Valuing corporate securities: some effects of bond indenture provisions." *J. Finance* 31(2), 351-367; correction Lin (2007), *Rev. Quant. Finance Acc.* 29, 173-180 | https://doi.org/10.1111/j.1540-6261.1976.tb01891.x ; https://doi.org/10.1007/s11156-007-0028-9 | Paid | High | First-passage default; no-touch closed form |
| Longstaff, F.A. & Schwartz, E.S. (1995). "A simple approach to valuing risky fixed and floating rate debt." *J. Finance* 50(3), 789-819 | https://doi.org/10.1111/j.1540-6261.1995.tb04037.x | Paid | Medium | First passage with Vasicek rates |
| Leland, H.E. (1994). "Corporate debt value, bond covenants, and optimal capital structure." *J. Finance* 49(4), 1213-1252 | https://doi.org/10.1111/j.1540-6261.1994.tb02452.x | Paid | Medium | Perpetual debt closed forms |
| Jarrow, R.A. & Turnbull, S.M. (1995). "Pricing derivatives on financial securities subject to credit risk." *J. Finance* 50(1), 53-85 | https://doi.org/10.1111/j.1540-6261.1995.tb05167.x | Paid | High | Constant-intensity risky zero |
| Duffie, D. & Singleton, K.J. (1999). "Modeling term structures of defaultable bonds." *Rev. Financial Stud.* 12(4), 687-720 | https://doi.org/10.1093/rfs/12.4.687 | Paid | High | Recovery of market value: discount at r + λL |
| Lando, D. (1998). "On Cox processes and credit risky securities." *Rev. Derivatives Res.* 2, 99-120 | https://doi.org/10.1007/bf01531332 | Paid | Medium | Doubly stochastic framework |
| ISDA CDS Standard Model: source code, "Standard CDS Examples", Markit 2012 "Numerical Fix" note | https://www.cdsmodel.com/assets/cds-model/docs/Standard%20CDS%20Examples.pdf ; https://www.cdsmodel.com/assets/cds-model/docs/20121115_ISDA%20CDS%20Standard%20Model%20-%20Numerical%20Fix.pdf | Free | High | Reference upfronts and accrual rebates |
| O'Kane, D. (2004). "Credit spreads explained." Lehman QCR | course copy https://www.sfu.ca/~rjones/econ482/readings/OKane_2004_CreditSpreadsExplained.pdf | Third-party | Medium | Credit triangle, spread measures |
| O'Kane, D. & Turnbull, S. (2003). "Valuation of credit default swaps." Lehman QCR | none legitimate | **Still unverified** | Low | Market-standard CDS model |
| Jamshidian, F. (2004). "Valuation of credit default swaps and swaptions." *Finance Stoch.* 8, 343-371 | https://doi.org/10.1007/s00780-004-0122-y | Paid | Low | CDS swaptions |
| JPMorgan (2001) par-spread approximation note; White, R. (OpenGamma) ISDA model note | none | **Still unverified** | Low | ISDA engine background |

### xVA

| Reference | Links | Access | Priority | What it unlocks |
|---|---|---|---|---|
| Brigo, D. & Masetti, M. (2005). "Risk neutral pricing of counterparty risk." In Pykhtin (ed.), *Counterparty Credit Risk Modelling*, Risk Books, ISBN 978-1-904339-76-2 (chapter-in-book not confirmed by a primary record); related SSRN 717344 | https://www.ma.imperial.ac.uk/~dbrigo/chapter_counterparty_riskmag.pdf ; https://doi.org/10.2139/ssrn.717344 | Free | High | IRS CVA = LGD·Σ ΔPD_i·Swaption_i (eqs. 5.4-5.6) |
| Sorensen, E.H. & Bollier, T.F. (1994). "Pricing swap default risk." *Fin. Analysts J.* 50(3), 23-33 | https://doi.org/10.2469/faj.v50.n3.23 | Paid | High | Original swaption-strip result |
| Brigo, D. & Pallavicini, A. (2007). "Counterparty risk pricing under correlation between default and interest rates." Chapman & Hall/CRC chapter, 63-81 | https://www.ma.imperial.ac.uk/~dbrigo/counterpartycorr.pdf ; https://doi.org/10.2139/ssrn.926067 ; https://doi.org/10.1201/9781584889267.ch4 | Free | Medium | Correlation → 0 recovers Brigo-Masetti (wrong-way risk) |
| Brigo, D., Pallavicini, A. & Papatheodorou, V. (2011). "Arbitrage-free valuation of bilateral counterparty risk for interest-rate products." *IJTAF* 14(6), 773-802 | https://arxiv.org/abs/0911.3331 ; https://doi.org/10.1142/s0219024911006759 | Free | Medium | Bilateral CVA/DVA for rates |
| Brigo, D., Capponi, A. & Pallavicini, A. (2014). "Arbitrage-free bilateral counterparty risk valuation under collateralization and application to credit default swaps." *Math. Finance* 24(1), 125-146 | https://doi.org/10.1111/j.1467-9965.2012.00520.x | Paid (arXiv unchecked) | Medium | Collateralised bilateral CVA |
| Brigo, D. & Chourdakis, K. (2009). "Counterparty risk for credit default swaps." *IJTAF* 12(7), 1007-1026 | https://doi.org/10.2139/ssrn.1133559 ; https://doi.org/10.1142/s0219024909005567 | Free (SSRN) | Low | CDS CVA |
| Burgard, C. & Kjaer, M. (2011). "Partial differential equation representations of derivatives with bilateral counterparty risk and funding costs." *J. Credit Risk* 7(3), 75-93 | https://doi.org/10.2139/ssrn.1605307 ; https://doi.org/10.21314/jcr.2011.131 | Free (SSRN) | High | V = V_rf + CVA + DVA + FVA (linear close-out case) |
| Piterbarg, V. (2010). "Funding beyond discounting: collateral agreements and derivatives pricing." *Risk*, Feb. 2010 | https://www.risk.net/derivatives/1596576/funding-beyond-discounting-collateral-agreements-and-derivatives-pricing | Paid | High | Collateral-rate discounting; FVA unit test |
| Green, A., Kenyon, C. & Dennis, C. (2014). "KVA: capital valuation adjustment by replication." *Risk*, Dec. 2014 | https://arxiv.org/abs/1405.0515 ; https://discovery.ucl.ac.uk/10140255/1/2014-12%20RISK%20kva.pdf ; https://doi.org/10.2139/ssrn.2400324 | Free | High | KVA integral structure |

## Identities that test our own outputs, filed by where they belong

The identities below fall into two homes. A **GoogleTest** (quant-modeling `tests/`) compares two outputs of our own code, or checks a property: a bound, a monotonicity, or a convergence slope measured in log-log. These tests need no printed number, so they suit models with no closed form. A **golden case** (AgenticEnv `benchmarks/golden/`) pins an exact value from a published source and runs it on the production path, the same pattern as the existing `production_heston.yaml` and `production_american.yaml`. A few identities serve both homes: the identity is a GoogleTest, and a published value of one side becomes a golden case. "Derived" in the source column marks an identity that the research notes worked out from the cited closed form rather than read as a numbered result. It is standard, but the equation number should be checked when the paper is ingested. The suggested test files are existing files whose names match the product; their current contents were not audited.

### Model-free identities (run on every engine)

| Identity | Established by | Home |
|---|---|---|
| max(Se^{−qT} − Ke^{−rT}, 0) ≤ C ≤ Se^{−qT}; C decreasing and convex in K; C(K−h) − 2C(K) + C(K+h) ≥ 0 | Merton 1973 | GoogleTest property over every (model, engine) pair |
| C − P = Se^{−qT} − Ke^{−rT} (European); Se^{−qT} − K ≤ C_A − P_A ≤ S − Ke^{−rT} (American) | Merton 1973 | GoogleTest, including trees and PDE |
| American call with q = 0 equals the European call | Merton 1973 | GoogleTest (`testBinomial`, `testPDE`, `testAmericanLsm`) |
| C_A(S,K,T,r,q,σ) = P_A(K,S,T,q,r,σ) under GBM | McDonald-Schroder 1998 | GoogleTest: the sharpest oracle for `lcp.hpp`, trees and LSM |
| Homogeneity P(λS, λK) = λP(S,K) in BS, Heston, Merton, Kou, Bates (not in absolute-level LV, nor SABR with β < 1); hence S·Δ + K·∂_K V = V and S²Γ = K²∂²_K V | Merton 1973; Reiss-Wystup 2001 | GoogleTest (AAD Greeks vs strike derivatives) |
| e^{rT}∂²C/∂K² ≥ 0, integrates to 1, and has mean F; digital = −∂C/∂K | Breeden-Litzenberger 1978 | GoogleTest |
| Any smooth European payoff equals its strike-strip replication; K_var = (2/T)e^{rT}[∫P/K² + ∫C/K²] | Carr-Madan 1998; DDKZ 1999 | GoogleTest (power and log contracts; variance swap vs vanilla strip) |
| Discrete calendar, butterfly and vertical spreads ≥ 0 on a price grid | Carr-Madan 2005; Davis-Hobson 2007 | GoogleTest on every calibrated surface (Dupire, SVI, SLV) |
| ∂_T w ≥ 0 and Durrleman g(k) ≥ 0 on total implied variance | Roper 2010 | GoogleTest (`testVolSurfacePipeline`, `testSVISurface`) |
| Wing slope of σ²T/\|k\| ≤ 2; for Heston it equals the moment-explosion value | Lee 2004; Andersen-Piterbarg 2007 | GoogleTest |
| In + out = vanilla (same barrier, same monitoring, rebate handled) | Indicator decomposition; Haug 2007 ch. 4 | GoogleTest on every barrier engine, including discrete and GPU |
| Asset-or-nothing − K·cash-or-nothing = call; cash call + cash put = DF; one-touch + no-touch = DF (no-touch paid at expiry); digital = limit of the call spread | Breeden-Litzenberger (derived) | GoogleTest (`testDigital`); the call-spread limit as a PDE/MC convergence test |
| PCS: C(K) = (K/F)·P(F²/K) at zero carry; down-and-in call (H ≤ K) = (K/H)·put(H²/K) when r = q, in BS, Heston (ρ = 0), symmetric jumps and SABR (β = 1, ρ = 0) | Carr-Ellis-Gupta 1998; Carr-Lee 2009 | GoogleTest: barrier engine vs vanilla engine for models with no barrier closed form |
| Static barrier replication converges as matching dates increase | Derman-Ergener-Kani 1995 | GoogleTest (BS) |
| Lookback ≤ Hobson bound built from the same model's vanillas | Hobson 1998 | GoogleTest |
| Basket ≤ comonotonic bound; geometric Asian ≤ arithmetic Asian; arithmetic ≥ Rogers-Shi or Curran lower bound | Hobson-Laurence-Wang 2005; Rogers-Shi 1995; Curran 1994 | GoogleTest |
| BS-PDE residual θ + (r−q)SΔ + ½σ²S²Γ − rV = 0 for any BS-priced product, path-dependent included; vega = σTS²Γ for Europeans | Merton 1973; Haug 2007 ch. 2 | GoogleTest: catches errors common to the tape and the bumps (wrong carry in θ) |
| AAD delta = forward pathwise delta on the same paths, to machine precision; equal to Malliavin and LR estimators within MC error | Giles-Glasserman 2006; Broadie-Glasserman 1996; Fournié et al. 1999 | GoogleTest (`testAAD*`, `testScriptIrAd`) |
| Implied vol round trip σ → price → σ to about 1e-15 for σ√T from 1e-8 upward | Jäckel 2015 | GoogleTest |

### Convergence orders (log-log slope tests)

| Property | Established by | Home |
|---|---|---|
| CRR/JR → BS at O(1/n) with an oscillating envelope; Leisen-Reimer at O(1/n²) for odd n; BBSR smooth | CRR 1979; Diener-Diener 2004; Leisen-Reimer 1996; Broadie-Detemple 1996 | GoogleTest (`testBinomial`, `testTrinomial`) |
| Crank-Nicolson on kink or digital payoffs: order 2 for value, delta and gamma only with a Rannacher start plus payoff averaging or strike-centred grids; oscillating gamma without | Rannacher 1984; Pooley-Vetzal-Forsyth 2003; Giles-Carter 2006 (Reisinger-Whitley in the kbase disputes one conjecture) | GoogleTest (`testPDE`), directly relevant to WP 33 P1 |
| Penalty/LCP American PDE at order 2 | Forsyth-Vetzal 2002 | GoogleTest; reference value from BENCHOP problem 1b |
| Euler weak order 1, strong order ½; Milstein strong order 1; Richardson 2V(Δt/2) − V(Δt) leaves O(Δt²) bias | Kloeden-Platen 1992; Talay-Tubaro 1990 | GoogleTest (`testPathSimulation`, `testMlmc`) |
| Discrete barrier = continuous barrier shifted by H·exp(±0.5826σ√Δt) with error o(1/√m); uncorrected error O(1/√m) | BGK 1997; Howison-Steinberg 2005 | GoogleTest (`testBarrierMonitoring`); exact discrete values from Fusai-Abrahams-Sgarra as golden |
| Discrete lookback ↔ continuous with a shift of the extremum; discrete Asian → continuous at O(1/N) | BGK 1999 | GoogleTest (`testLookback`, `testAsianOption`) |
| Heston trapezoid integration on the Lewis K = 100 call: errors about 8.9e-2, 1.3e-4, 1.3e-7, 1.2e-10, 1.2e-13 for n = 10..50 (exponential) | QuantLib `hestonmodel.cpp`, on Lewis's reference | GoogleTest (`testHestonCOS`) |

### Equity single-asset degenerate identities

| Identity | Established by | Home |
|---|---|---|
| Piecewise-constant r(t), q(t), σ(t) → BS with r̄, q̄ and σ̄² = (1/T)∫σ² | Merton 1973 | GoogleTest (analytic to machine precision; PDE/MC to tolerance) |
| F = Se^{(r−q)T}; with cash dividends F = (S − ΣD_iP(0,t_i))/P(0,T); zero-strike call with cash dividends = S − PV(dividends) | No-arbitrage; tested in QuantLib `dividendoption.cpp` | GoogleTest |
| Spot-drop cash-dividend European = BS basket option | Healy 2021 | GoogleTest: dividend PDE vs basket engine (WP 33 P1) |
| American price ≥ max(European, intrinsic); large T → perpetual closed form | Merton 1973; McKean 1965 | GoogleTest |
| Down-out with H → 0 is the vanilla; S on the barrier pays the rebate; double barrier with L → 0, U → ∞ gives single barrier or vanilla | Rubinstein-Reiner 1991; Kunitomo-Ikeda 1992 (derived) | GoogleTest (`testBarrier`, `testKnockOut`); Haug p. 72 rebate-only rows also golden |
| Asian with one fixing at T = European; σ → 0 gives the discounted intrinsic value of the deterministic average; fixed/floating symmetry | Kemna-Vorst 1990 (derived); Henderson-Wojakowski 2002 | GoogleTest (`testAsianOption`) |
| Forward start reset at t = 0 = vanilla; forward-start price linear in S | Rubinstein 1991 (via Haug) | GoogleTest |
| Chooser = call(K, T) + put(K·e^{−(r−q)(T−t)}, t), adjusted for q | Rubinstein 1991 (via Haug) | GoogleTest |
| Compound parity: call-on-call − put-on-call = C_BS(T₂, K₂) − K₁·DF(T₁) | Geske 1979 (derived) | GoogleTest. Check run for this report: 17.5945 − 21.1965 = −3.6020 against −3.60182 from BS, so the sitmo values satisfy parity to 1.8e-4 |
| Power option = BS on S^n with vol nσ and an adjusted drift | Heynen-Kat 1996 | GoogleTest; golden if Haug values are transcribed |
| Gap option = vanilla when trigger = strike | Haug 2007 | GoogleTest |
| Autocall with one observation date = digital + down-and-in put; Phoenix with coupon barrier at 0 = strip of cash flows | Deng-Mallett-McCann 2011 (decomposition) | GoogleTest (`testStructuredProducts`) |

### Multi-asset, quanto and volatility-derivative identities

| Identity | Established by | Home |
|---|---|---|
| Exchange = BS call with spot S₁e^{−q₁T}, strike S₂e^{−q₂T}, r = 0 and σ² = σ₁² + σ₂² − 2ρσ₁σ₂; σ₁ = σ₂ with ρ = 1 gives the discounted forward intrinsic value | Margrabe 1978 | GoogleTest; Haug table values golden |
| Kirk, BjS and Li-Deng-Zhou are exact at K = 0 (Margrabe); the Carmona-Durrleman bound is exact at K = 0, x₁ = 0, x₂ = 0 and ρ = −1; BjS ≤ exact price | Carmona-Durrleman 2003 Prop. 5; Bjerksund-Stensland 2014 | GoogleTest to machine precision |
| C_max + C_min = C₁ + C₂; max + min = S₁ + S₂; exchange(1,2) − exchange(2,1) = S₁e^{−q₁T} − S₂e^{−q₂T}; ρ = 1 with identical assets collapses to the vanilla | Stulz 1982 (derived); QuantLib `testStulzPerfectCorrelation` | GoogleTest (`testRainbow`). The QuantLib Stulz table passes this parity (17.565 + 10.898 = 28.463 against 2 × 14.2313) |
| One asset: basket, rainbow, Everest and Atlas = BS. ρ = 1 with equal σ: basket = BS on Σw_iF_i, and every moment-matching method is exact. Geometric basket always lognormal. Zero vol: discounted payoff on forwards | Levy 1992; Gentle 1993; Deelstra-Liinev-Vanmaele 2004 (derived) | GoogleTest (`testBasket`, `testMultiAssetBSSimModel`) |
| Deelstra lower bound ≤ basket price ≤ comonotonic upper bound, with the bounds coinciding at ρ = 1 and equal vols | Deelstra-Liinev-Vanmaele 2004 | GoogleTest |
| Everest with two assets = worst-of (Stulz); Himalaya with identical assets at ρ = 1 = sum of forward-start payoffs; Atlas with nothing removed = basket | Derived from Stulz and Margrabe | GoogleTest (the only available oracle for mountain ranges) |
| Quanto forward F_q = S₀e^{(r_f − q − ρσ_Sσ_X)T}; ρ = 0 or σ_X = 0 removes the adjustment; composite = BS with σ² = σ_S² + σ_X² + 2ρσ_Sσ_X | Reiner 1992; Haug quanto chapter (derived) | GoogleTest (`testQuanto`) to machine precision on analytic, MC and PDE |
| Flat BS: K_var = σ²; replicated strike decreases towards σ² as ΔK → 0; Heston K_var = θ + (v₀ − θ)(1 − e^{−κT})/(κT); Merton QV = σ² + λ(μ_J² + δ_J²); discrete → continuous as N → ∞ | DDKZ 1999 (Fig. 5, App. A); Swishchuk 2004; Broadie-Jain 2008; Jarrow et al. 2013 | GoogleTest; DDKZ Table 1 golden |
| ATM IV ≤ VOL₀ ≤ √K_var in any model (collapses to σ in BS); Brockhaus-Long converges to MC as vol-of-vol → 0 | Carr-Lee Prop. 6.1; Brockhaus-Long 2000 | GoogleTest |
| ρ_imp = (σ_I² − Σw_i²σ_i²)/(Σ_{i≠j}w_iw_jσ_iσ_j); all ρ_ij = ρ gives ρ_imp = ρ; ρ = 1 gives the Bossu proxy = 1 | Jacquier-Slaoui §3.1 | GoogleTest (algebra; guard n = 1) |

### Stochastic vol, jumps, local vol and SLV identities

| Identity | Established by | Home |
|---|---|---|
| Heston ξ → 0 = BS with σ² = [θT + (v₀ − θ)(1 − e^{−κT})/κ]/T, for any ρ. Use ξ = 1e-6, κ ≠ 0 and v₀ ≠ θ: QuantLib only tests v₀ = θ | Derived from the SDE; QuantLib `testAnalyticVsBlack` (2e-7) | GoogleTest (`testHeston`, `testHestonCOS`, `testHestonQE`) |
| e^{−rT}P₂ = cash-or-nothing call; S·P₁ = asset-or-nothing call | Heston 1993 | GoogleTest (Fourier digital vs MC) |
| Heston ρ = 0: price = E[BS(V̄)] by conditional MC on the CIR integrated variance; ρ ≠ 0: Romano-Touzi conditional estimator agrees within MC error at a far smaller standard error | Hull-White 1987; Romano-Touzi 1997; Willard 1997 | GoogleTest (`testVarianceReduction`, `testHeston`) |
| Heston, SABR (β = 1) and Bergomi with ρ = 0 give a smile symmetric in ln(K/F); PCS holds in Heston only at ρ = 0 and zero carry | Renault-Touzi 1996; Carr-Lee 2009 | GoogleTest: one ρ = 0 fixture serves both |
| Piecewise Heston with equal pieces = constant Heston (1e-7 / 1e-9); characteristic function to 100ε | Mikhailov-Nögel 2003; Elices 2008 (kbase) | GoogleTest |
| Original and "little trap" characteristic functions agree away from branch cuts; the trap form matches the reference on the Kahl-Jäckel case | Albrecher et al. 2007; Kahl-Jäckel 2005; Lord-Kahl 2010 | GoogleTest; 4.95212 golden |
| Lewis/COS/Carr-Madan FFT prices equal | Carr-Madan 1999; Fang-Oosterlee 2008; Lewis 2001 | GoogleTest |
| λ = 0 exactly (not 1e-4): Bates → Heston, Merton → BS, Kou → BS; also λ = 1e-8 for continuity. Merton with μ_J, δ_J → 0 = BS with the same total variance. Haug parametrisation γ → 0 = BS(σ = 0.25) | Merton 1976; Bates 1996; Kou 2002 (derived); QuantLib `batesmodel.cpp` (Black limit 2e-7, Merton limit 2e-8) | GoogleTest (`testMertonJumpDiffusionSimModel`, `testKouJumpDiffusionSimModel`, `testBatesSimModel`) |
| Merton series = Fourier = MC = PIDE | Merton 1976 | GoogleTest |
| SABR: β = 1, ν → 0 → BS(α); β = 0, ν → 0 → Bachelier(α); ν → 0 with general β → CEV (Schroder); ρ = 0 → Antonov-Spector exact price vs SABR MC; Hagan continuous as β → 1 | Hagan et al. 2002; Schroder 1989; Antonov-Spector 2012; Obłój 2008 | GoogleTest (`testSABR`, `testSABRPDE`, `testSABRSimModel`) |
| ATM \|C_BS − C_Bach(σ_N = σS)\| ≤ C·(σ√T)³·S, order 3 in log-log | Schachermayer-Teichmann 2008 | GoogleTest |
| Rough Bergomi: E[V_t] = ξ₀(t) for all H (Wick exponential); at H = ½ the variance is ξ₀(t)·exp(ηW_t − ½η²t), the k → 0 limit of Bergomi 2005, so it must match a direct lognormal-variance simulation and the mixing estimator; put-call parity only where S is a true martingale | Bergomi 2005; Gassiat 2019 | GoogleTest (`testRoughBergomi*`) |
| Dupire on a flat surface returns σ; on σ(t) it returns the forward vol; SVI local variance in closed form vs finite differences; Dupire forward PDE = backward PDE for all strikes | Dupire 1994; Gatheral 2006 | GoogleTest (`testLocalVol`, `testDupireFromSVI`) |
| Heston prices → Dupire LV → LV engine reprices Heston vanillas; barriers and forward-starts differ (expected model risk) | Gyöngy 1986; Brunick-Shreve 2013 | GoogleTest: the single most valuable LV/SV/SLV integration test |
| SLV with L ≡ 1 = Heston (vanillas and exotics); SLV calibrated to a Heston-generated surface gives L ≈ 1 and Heston exotic prices; ξ → 0 with v₀ = θ reduces SLV to pure LV | Gyöngy 1986; Ren-Madan-Qian 2007; van der Stoep et al. 2014 | GoogleTest (`testSLVHestonExotics`, which already covers the exotic case, #432 lot 5); BENCHOP-SLV values golden |

### Rates, hybrid and FX identities

| Identity | Established by | Home |
|---|---|---|
| Curve-fitted HW (and extended CIR) reprices every P(0,T) | Hull-White 1990 | GoogleTest (`testShortRateModels`, `testCurveClosedForms`) |
| HW a → 0 = Ho-Lee: B → T − t, ZCB-option variance σ²(T−S)²(S−t); Vasicek a → 0: P = exp(−r₀T + σ²T³/6) | Ho-Lee 1986; Brigo-Mercurio ch. 3 (derived) | GoogleTest; QuantLib's 60-digit values as golden |
| σ = 0: deterministic short rate; bond options = intrinsic forward values; caplets = max(F − K, 0)·τ·P | Vasicek 1977; Brigo-Mercurio (derived) | GoogleTest |
| Caplet = (1 + τK) puts on P(T, T+τ) at strike 1/(1 + τK); a one-cash-flow swaption = caplet; a one-coupon bond option = ZCB option | Jamshidian 1989; Henrard 2009 Thm 2 (n = 1) | GoogleTest analytic-vs-analytic at 1e-12 |
| Jamshidian sum of ZCB options = Henrard Theorem 2 = HW tree = HW PDE | Jamshidian 1989; Henrard 2003/2009; Hull-White 1994 | GoogleTest (`testRates`, `testTrinomial`) |
| G2++ with η = 0 = HW 1F (ZCB, caps, swaptions) | Brigo-Mercurio ch. 4 (derived) | GoogleTest |
| Cap − floor = payer swap; cap − floor = collar; ATM cap rate = ATM floor rate = par swap rate | QuantLib `capfloor.cpp` (1e-10) | GoogleTest |
| CIR: positivity under Feller 2κθ ≥ σ²; σ → 0 deterministic; CIR intensity survival = CIR bond with r → λ | CIR 1985 | GoogleTest (`testCredit`, `testShortRateModels`) |
| Futures-FRA convexity = 0 at σ = 0, increasing in σ and T; continuous at a → 0 (0.0568611 vs 0.0568627) | Flesaker 1993; Kirikos-Novak 1997 via QuantLib | GoogleTest; QuantLib values golden with a provenance flag |
| BS + HW equity option = Black on the forward with ∫(σ_S² + 2ρσ_Sσ_P + σ_P²); σ_r = 0 gives BS | Merton 1973; Rabinovitch 1989 | GoogleTest (`testHybrid`, `testCurveAwareBSSimModel`) |
| HHW η_r → 0 = Heston; HHW ξ → 0 = BS + HW | Grzelak-Oosterlee 2011 | GoogleTest |
| GK(S,K,r_d,r_f,σ) = BS(q = r_f) at 1e-14; Black-76 = GK with r_f = r_d = BS(q = r) on F; FX option with stochastic bonds and deterministic rates = GK | Garman-Kohlhagen 1983; Grabbe 1983; Black 1976 | GoogleTest |
| Currency reversal: C_dom(S,K; r_d, r_f) = S·K·P_for(1/S, 1/K; r_f, r_d); under Heston with ρ → −ρ and measure-adjusted θ, κ | Change of numéraire (derived); Geman-El Karoui-Rochet 1995 | GoogleTest |
| CIP F = S·DF_f/DF_d; two-currency HW FX option = Amin-Jarrow closed form; cross-currency swap MC NPV = deterministic value within MC error; foreign short rate gains drift −ρσ_fσ_X under the domestic measure | Amin-Jarrow 1991; Brigo-Mercurio ch. 14 | GoogleTest (`testCrossCurrencyExposure`) |
| ATM DNS strike K = Fe^{σ²T/2} (no premium adjustment), Fe^{−σ²T/2} (with it); spot delta at K_DNS = ½e^{−r_fT}; strike ↔ delta round trip per convention | Reiswich-Wystup 2010/2012 | GoogleTest |
| Vanna-volga returns the three pillar vols exactly and collapses to flat when they are equal | Castagna-Mercurio 2007 | GoogleTest |

### Commodity, credit and xVA identities

| Identity | Established by | Home |
|---|---|---|
| Schwartz-Smith σ_χ = 0, χ₀ = 0 (or κ → ∞ with σ_χ²/2κ → 0) = Black-76 with σ = σ_ξ; futures vol → σ_ξ as T → ∞; E*[F_{T,t}] = F_{T,0}; Table 1 map gives identical Gibson-Schwartz prices | Schwartz-Smith 2000 eq. (9), §3.2, §4 | GoogleTest (`testSchwartzSmithSimModel`) |
| Schwartz one-factor κ → 0 = GBM; Miltersen-Schwartz with deterministic rates and convenience yield = Black-76 | Schwartz 1997; Miltersen-Schwartz 1998 | GoogleTest |
| Merton structural: equity + debt = V₀; debt + put = riskless bond; s → 0 as σ_V → 0 or T → 0 (L < 1) | Merton 1974 | GoogleTest (`testMertonStructural`) |
| Black-Cox survival = BS no-touch probability; barrier → 0 recovers Merton | Black-Cox 1976 | GoogleTest, shared with the barrier routines |
| Flat hazard, continuous premium: protection = (1−R)λ/(λ+r)(1 − e^{−(λ+r)T}), annuity = (1 − e^{−(λ+r)T})/(λ+r), par spread = λ(1−R) exactly; quarterly premiums deviate at O(Δt); bootstrap(price(λ)) = λ | Credit triangle; QuantLib `testForwardStartingProtection` | GoogleTest (`testCredit`) |
| Jarrow-Turnbull with δ = 0: risky zero = P(0,T)e^{−λT}; Duffie-Singleton RMV: P(0,T)e^{−λLT} | Jarrow-Turnbull 1995; Duffie-Singleton 1999 | GoogleTest |
| Normal exposure V_t = μt + σ√tZ: EE = μtN(μ√t/σ) + σ√tφ(μ√t/σ); with μ = 0, EE = σ√t/√(2π), PFE_α = σ√tΦ⁻¹(α), EPE = (2/3)σ√T/√(2π) | Gregory 2020 (appendix numbering unverified; derived) | GoogleTest (`testExposureMetrics`) |
| Forward under GBM: discounted EE(t) = DF(0,T)·Black(F₀, K, σ, expiry t) | Derived | GoogleTest (`testExposureEngine`) |
| Long option with no intermediate cash flows: E[D(0,t)V_t⁺] = V₀ for all t, so with independent default CVA = LGD·V₀·PD(0,T) | Martingale property (derived) | GoogleTest: the cleanest CVA test, valid for any model and for the GPU exposure engine |
| IRS CVA (independent default) = LGD·Σ ΔPD_i·Swaption_HW(T_i); FX forward analogue with GK options | Brigo-Masetti 2005 eqs. (5.4)-(5.6); Sorensen-Bollier 1994 | GoogleTest (`testXvaIntegrals`) |
| Correlation → 0 recovers the independent result; DVA_A = CVA_B for the mirror trade | Brigo-Pallavicini 2007 | GoogleTest (`testWrongWayRisk`) |
| Burgard-Kjaer: zero spreads and intensities give V = V_rf; risk-free close-out with constant intensities gives the linear decomposition, matched by quadrature of E[V⁺], E[V⁻] | Burgard-Kjaer 2011 | GoogleTest |
| r_C = r gives standard discounting; constant r_F − r_C = s gives an uncollateralised single cash flow = collateralised × e^{−sT} | Piterbarg 2010 | GoogleTest (`testCollateral`) |
| KVA = −∫γ_K K(t)e^{−∫(r+λ_B+λ_C)}dt; zero capital or zero γ_K gives KVA = 0 | Green-Kenyon-Dennis 2014 | GoogleTest (`testCapitalProjection`) |

## Over two hundred ready values, but fewer independent ones

Each row below gives inputs, the value, the printed source and the tolerance its source uses. The status column carries the provenance rule the golden corpus needs:

| Status | Meaning |
|---|---|
| **IND** | An independent published value, or an exact closed form evaluated to the digits given |
| **HAUG** | Haug's printed or VBA value, as transcribed by QuantLib with page numbers |
| **ERRATUM** | A printed value known to be wrong; use the corrected one |
| **QL-HP** | A closed form evaluated by QuantLib in high-precision arithmetic: arithmetically independent, but sourced from QuantLib, so cite QuantLib with the commit |
| **RECOMP** | Recomputed by QuantLib from a paper's setup, "derived from" rather than copied, so the paper's printed digits may differ |
| **QL-REG** | A QuantLib-internal regression with no external source. Use it as a cross-engine check, never as a golden reference |
| **UNV** | Digits or parameters not verified against the source |

All QuantLib rows were read from `lballabio/QuantLib` master on 2026-12-05; pin the commit when ingesting. Inputs follow QuantLib's order (type, K, S, q, r, T, σ) unless stated otherwise.

### Black-Scholes European, American and dividends

| Case | Inputs | Value | Source | Tol | Status |
|---|---|---|---|---|---|
| European call | K=65, S=60, q=0, r=0.08, T=0.25, σ=0.30 | 2.1334 | Haug 1998 pp. 2-8 via QL `europeanoption.cpp` | 1e-4 | HAUG (BS gives 2.13337) |
| European put | K=95, S=100, q=0.05, r=0.10, T=0.5, σ=0.20 | 2.4648 | same | 1e-4 | HAUG |
| European put = call at forward-ATM | K=19, S=19, q=r=0.10, T=0.75, σ=0.28 | 1.7011 (both) | same | 1e-4 | HAUG (BS: 1.701051 for both) |
| European call | K=1.60, S=1.56, q=0.08, r=0.06, T=0.5, σ=0.12 | 0.0291 | same | 1e-4 | HAUG |
| European put | K=70, S=75, q=0.05, r=0.10, T=0.5, σ=0.35 | 4.0870 | same | 1e-4 | HAUG |
| European call, Haug p. 24 column | K=100, q=r=0.10, T=0.10: (S=90, σ=0.15) 0.0205; (100, 0.15) 1.8734; (110, 0.15) 9.9413; (90, 0.25) 0.3150; (100, 0.25) 3.1217 | as listed | Haug 1998 p. 24 | 1e-4 | HAUG |
| European call | K=40, S=42, q=0.08, r=0.04, T=0.75, σ=0.35 | 5.0975 | Haug 1998 p. 27 via QL | 1e-4 | HAUG (BS gives 5.09755) |
| European with a discrete dividend | Hull 5th ed. Ex. 12.8 (inputs to read in QL `dividendoption.cpp`) | 3.67 | Hull 5th ed. p. 253 | 1e-2 | IND (UNV inputs) |
| American BAW call, T=0.10 | K=100, q=r=0.10: (S, σ) = (90, 0.15) 0.0206; (100, 0.15) 1.8771; (110, 0.15) 10.0089; (90, 0.25) 0.3159; (100, 0.25) 3.1280; (110, 0.25) 10.3919; (90, 0.35) 0.9495; (100, 0.35) 4.3777; (110, 0.35) 11.1679 | as listed | Haug 1998 p. 24 via QL `americanoption.cpp` | QL's | HAUG (approximation values, not true prices) |
| American BAW call, T=0.50 | same K, q, r: (90, 0.15) 0.8208; (100, 0.15) 4.0842; (110, 0.15) 10.8087; (90, 0.25) 2.7437; (100, 0.25) 6.8015; (110, 0.25) 13.0170; (90, 0.35) 5.0063 | as listed | same | QL's | HAUG (approximation) |
| American Bjerksund-Stensland call | K=40, S=42, q=0.08, r=0.04, T=0.75, σ=0.35 | 5.2704 | Haug 1998 p. 27 | QL's | HAUG (approximation) |
| American BjS put | K=40, S=36, q=0, r=0.06, T=1, σ=0.20 | 4.4531 | Haug VBA via QL | QL's | HAUG (VBA) |
| BjS low-vol degenerate | Call K=S=100, q=r=0.05, T=1, σ=0.0021 | 0.08032314 | QL | QL's | QL-REG |
| BjS very large vol | Put K=100, S=110, q=r=0.05, T=1, σ=10 | 99.20350 (CRR 4001 steps: 99.20338) | QL QdFp | QL's | QL-HP |
| Ju-Zhong puts (Exhibit 3) | q=0, r=0.0488, σ=0.2 unless stated: (K=35, S=40, T=0.0833) 0.006; (35, 40, 0.3333) 0.201; (35, 40, 0.5833) 0.433; (40, 40, 0.0833) 0.851; (45, 40, 0.5833, σ=0.4) 7.367 | as listed | Ju-Zhong 1999 Exh. 3 via QL | 1e-3 | IND (approximation values; the 0.0488 grid is Geske-Johnson / Broadie-Detemple) |
| Ju-Zhong long-dated calls (Exhibit 6) | K=100, q=0.07, r=0.03, T=3, σ=0.2: S=80 2.605; 90 5.182; 100 9.065; 110 14.430; 120 21.398 | as listed | Ju-Zhong 1999 Exh. 6 | 1e-3 | IND (approximation) |
| True American put (high precision) | S=K=100, q=0.05, σ=0.25, T=1 (Act/365): r=0.05 → 0.1069527028247546; r=0.075 → 0.3671112309062572 | as listed | Andersen-Lake-Offengenden (kbase), FP-A (l,m,n) = (65,8,32), reproduced in QL | 1e-11 (converged value 1e-8) | IND. Note that a put worth 0.107 at the money looks low for these inputs: read the exact parameter set in QL `americanoption.cpp` before hard-coding |

### Barriers, digitals, lookbacks

| Case | Inputs | Value | Source | Tol | Status |
|---|---|---|---|---|---|
| Down-out call, rebate 3 | S=100, q=0.04, r=0.08, T=0.5, σ=0.25, H=95: K=90 9.0246; K=100 6.7924; K=110 4.8759 | as listed | Haug 1998 p. 72 via QL `barrieroption.cpp` (full in/out, call/put table in the file) | QL's | HAUG |
| Down-out at H = S | same, H=100 | 3.0000 (rebate only) | same | QL's | HAUG; also an exact identity |
| Up-out call, rebate 3 | H=105: K=90 2.6789; K=100 2.3580; K=110 2.3453 | as listed | same | QL's | HAUG |
| Down-out put (Brownian-bridge paper) | H=45, K=50, S=50, q=−0.05, r=0.10, T=1, σ=0.5 | 5.477 | Beaglehole-Dybvig-Zhou 1997 via QL `testBeagleholeValues` | QL's | IND |
| Down-in (El Babsiri-Noel) | σ=0.10, S=100, H=90 (rest in QL) | 0.07187 | El Babsiri-Noel 1998 via QL | QL's | IND (UNV inputs) |
| Double knock-out call (Ikeda-Kunitomo) | K=S=100, q=0, r=0.1; L=50, U=150: T=0.25 → σ 0.15/0.25/0.35 = 4.3515/6.1644/7.0373; T=0.5 → 6.9853/7.9336/6.5088. L=60, U=140, T=0.25 → 4.3505 (σ 0.15), 5.8500 (σ 0.25) | as listed | Haug 2007 p. 156ff via QL `doublebarrieroption.cpp` | QL's | HAUG |
| Cash-or-nothing put | K=80, S=100, q=r=0.06, T=0.75, σ=0.35 | 2.6710 | Haug 1998 p. 88 via QL `digitaloption.cpp` | QL's | HAUG |
| Two binary-barrier rows of Haug 1998 p. 95 | (Put, K=100, S=105, q=0, r=0.10, T=0.5, σ=0.20) → 64.8426; (Call, K=100, S=95, same) → 77.7017 (barrier level and payoff type to be read in QL) | as listed | QuantLib comment: "Haug value is wrong here, Haug VBA code is right" | QL's | **ERRATUM**: use the VBA values, never the printed ones |
| Binary barrier cases 13-28; double-barrier cash-or-nothing | as in QL | as in QL | Haug 2007 pp. 180-181 via QL `binaryoption.cpp`, `doublebinaryoption.cpp` | QL's | HAUG |
| Cash-or-nothing call, payoff K·1{S_T>K} | S=100, K=120, r=0.05, q=0, T=0.1, σ=0.2 | 0.27330649649… | Fang-Oosterlee 2008 Table 3 | 1e-11 | IND. The payoff pays K, not 1: e^{−rT}N(d₂) alone is 0.0022776, and 120 × that is 0.27331 |
| Floating lookback | (Call, min=100, S=100, q=0, r=0.05, T=1, σ=0.3) 23.7884; (Call, 100, 100, 0, 0.05, 0.2, 0.3) 10.7190; (Call, 100, 110, 0, 0.05, 0.2, 0.3) 14.4597; (Put, max=100, S=100, q=0, r=0.10, T=0.5, σ=0.3) 15.3526; (Put, 110, 100, …) 16.8468; (Put, 120, 100, …) 21.0645 | as listed | BGK 1999 pp. 70-74 via QL `lookbackoptions.cpp` | 1e-4 | IND (UNV whether these are BGK's continuous or discrete column; QL uses them as continuous) |
| Floating lookback | Call, min=100, S=120, q=0.06, r=0.10, T=0.5, σ=0.3 | 25.3533 | Haug 1998 pp. 61-62 | 1e-4 | HAUG |
| Fixed lookback call | S=max=100, q=0, r=0.10, T=0.5; σ = 0.1/0.2/0.3: K=95 13.2687/18.9263/24.9857; K=100 8.5126/14.1702/20.2296; K=105 4.3908/9.8905/15.8512 | as listed | Haug 1998 pp. 63-64 | 1e-4 | HAUG |

### Asians and other single-asset exotics

| Case | Inputs | Value | Source | Tol | Status |
|---|---|---|---|---|---|
| Continuous geometric Asian | S=80, K=85, q=−0.03, r=0.05, σ=0.2 (T=90 days Act/360, put per Haug's example) | 4.6922 | Haug pp. 96-97 via QL `asianoptions.cpp` | QL's | HAUG (UNV type and T) |
| Discrete arithmetic (Turnbull-Wakeman) | S=100, b=0, r=0.05, first fixing 1/52, T=0.5, 26 fixings, σ=0.2: call K=80 19.5152; put K=80 0.0090; call K=90 10.1437; put K=90 0.3906; call K=100 3.2700 | as listed | Haug Table 4-28 p. 201 via QL | QL's | HAUG (approximation) |
| Levy approximation | (Call, S=6.80, A=6.80, K=6.90, q=0.09, r=0.07, σ=0.14, 180 days, 0 elapsed) 0.0944; the put 0.2237. (Call, S=100, A=100, K=95, q=0.05, r=0.1, σ=0.15, 270 days, elapsed 0/90/180) 7.0544/5.6731/5.0806; K=100: 3.7845/1.9964/0.6722; K=105, σ=0.35: 5.4071/2.1359/0.1552 | as listed | Haug pp. 99-100 via QL | QL's | HAUG (approximation) |
| Continuous arithmetic Asian, Fu-Madan-Wang / Linetsky cases | K=2, q=0, (r, σ, T, S₀): (0.02, 0.10, 1, 2.0) 0.055986; (0.18, 0.30, 1, 2.0) 0.218388; (0.0125, 0.25, 2, 2.0) 0.172269; (0.05, 0.50, 1, 1.9) 0.193174; (0.05, 0.50, 1, 2.0) 0.246416; (0.05, 0.50, 1, 2.1) 0.306220; (0.05, 0.50, 2, 2.0) 0.350095 | as listed | Linetsky 2004 as checked by QL `testVecerEngine`; 4-5 digit versions printed in Willems Table 1 | 6 digits | IND (the 10-digit values are **UNV**) |
| Forward start (cliquet) | S=60, q=0.04, r=0.08, σ=0.30, reset 90 days, maturity 360 days (Act/360), moneyness 1.1 call | 4.4064 | Haug p. 37 via QL `cliquetoption.cpp` | 1e-4 | HAUG |
| Simple chooser | S=K=50, q=0, r=0.08, σ=0.25, choose at 90 days, expiry 180 days (Act/360) | 6.1071 | Haug pp. 39-40 via QL `chooseroption.cpp` | 3e-5 | HAUG |
| Compound put-on-call | mother K=50, daughter K=520, S=500, q=0.03, r=0.08, T₁=0.25, T₂=0.5, σ=0.35 | 21.1965 | Haug 2007 via QL `compoundoption.cpp` | 1e-3 | HAUG |
| Compound call-on-call / call-on-put / put-on-put | same inputs | 17.5945 / 18.7128 / 15.2601 | sitmo.com via QL | 1e-3 | Not a paper. Parity checked here to 1.8e-4: use only as a cross-check |

### Heston, jumps and other stochastic-volatility models

| Case | Inputs | Value | Source | Tol | Status |
|---|---|---|---|---|---|
| Heston, Lewis reference | S=100, T=1, r=0.01, q=0.02, v₀=0.04, κ=4, θ=0.25, ξ=1, ρ=−0.5. K=80: put 7.958878113256768285, call 26.774758743998854221. K=100: put 17.055270961270109413, call 16.070154917028834278. K=120: put 29.811026202682471843, call 9.024913483457835636 | as listed | Lewis, Wilmott forum "Heston – Reference Prices" (Dec 2015), via QL `testAlanLewisReferencePrices` | 1e-12 relative | IND (thread digits not seen directly; QL transcription) |
| Heston stress case | S=100, K=200, T=10, v₀=θ=0.16, κ=1, ξ=2, ρ=−0.8, r=q=0, call | 4.95212 | Kahl-Jäckel 2005 via QL | 2e-5 analytic/COS; 5e-2 FD; 0.1 QMC; 0.2 MC | IND |
| Heston COS paper | S=K=100, r=q=0, κ=1.5768, ξ=0.5751, θ=0.0398, v₀=0.0175, ρ=−0.5711. Call T=1 5.785155435; T=10 22.318945791474590 | as listed | Fang-Oosterlee 2008 eq. (52) (MPRA text) | about 1e-7 at T=1 | IND (some later papers quote 5.785155450, unverified; recompute with Lewis) |
| Variance Gamma | K=90, inputs of eq. (54) (to read in the paper) | T=0.1: 19.09935472…; T=1: 10.993703186… | Fang-Oosterlee 2008 Table 7 | as printed | IND (UNV inputs) |
| CGMY | Tables 8-9 | — | COS with N = 2^19 | — | Not independent: do not use |
| Heston COS regressions | call K=120 9.364410588426075; call K=250 0.01036797658132471; put K=80 5.319092971836708; put K=10 0.01032681906278383; ATM put across schemes 10.147041515497 | as listed | QL `hestonmodel.cpp` | 1e-10 | QL-REG |
| Heston FD barrier, discrete-dividend call; DAX calibration SSE (Heston 177.2, time-dependent 74.4, Bates 36.6) | — | — | QL | — | QL-REG: cross-engine only |
| Merton 1976, Haug grid | S=100, r=0.08, q=0, total vol 0.25; jump vol = 0.25·√(γ/λ), diffusion vol = 0.25·√(1−γ), mean log-jump = −½·jumpvol². Example γ=0.25, λ=1, K=100: T=0.1 3.42; T=0.25 5.88; T=0.5 8.95. Full grid γ ∈ {0.25, 0.5, 0.75}, λ ∈ {1, 5, 10}, T ∈ {0.1, 0.25, 0.5}, K = 80..120 | as listed | Haug 1998 p. 9 table, corrected in QL `jumpdiffusion.cpp` | 1e-2 | HAUG corrected. **ERRATUM**: printed Haug values differ where the series was truncated at 11 terms, e.g. γ=0.25, λ=10, T=0.5, K=80 is 23.61 in QL against 23.28 printed (likewise 15.42 vs 15.20, 9.03 vs 8.89) |
| Bates → Black limit | ξ=λ=1e-4, ρ=0, S=32, K=30 put, T=0.5, r=0.1, q=0.04, v₀=θ=0.05 | BS value | QL `batesmodel.cpp` | 2e-7 | Identity |
| Bates → Merton limit | ξ=1e-4, v₀=θ=0.0433, λ=2, μ_J=−0.2, δ_J=0.2, K=95 put, T=1/3/5 | Merton series | same | 2e-8 relative | Identity |
| Heston discrete geometric Asian | K=90/100/110, 30…1095 days (range 10.2732 … 7.3315) | per table | Kim, Kim, Kim & Wee 2016 Tables 1-3 via QL; Kim-Wee 2014 *QF* 14(10) Tables 1, 4 | QL's | IND (UNV full rows) |
| Heston arithmetic Asian | K=60…140 → 42.5990, 29.3698, 18.2360, 10.0565, 4.9609 (inputs in QL) | as listed | Zeng-Kwok 2013 Table 4 (cited by QL with Albrecher-Mayer-Schoutens 2008 and Ballestra-Pacelli-Zirilli 2007; full citations not verified) | QL's | IND (UNV inputs and citation) |

### Multi-asset, quanto and variance swaps

| Case | Inputs | Value | Source | Tol | Status |
|---|---|---|---|---|---|
| Margrabe exchange | S₁=22, S₂=20, q₁=0.06, q₂=0.04, r=0.10, T=0.10, σ₁=0.20. σ₂=0.15: ρ = −0.5/0/0.5 → 2.125/2.199/2.283. σ₂=0.20 → 2.045/2.091/2.152. σ₂=0.25 → 1.974/1.989/2.019 | as listed | QL `margrabeoption.cpp` ("article p.52"; attribution to Haug unverified) | 1e-3 | HAUG (UNV page) |
| Kirk spread on futures | F₁=122, F₂=120, K=3, r=0.10, T=0.1, σ₁=σ₂=0.20: ρ=−0.5 4.7530; ρ=0 3.7970; ρ=0.5 2.5537 | as listed | Haug 1998 pp. 59-60 via QL `basketoption.cpp` | 1e-3 | HAUG (Kirk approximation, not the exact price) |
| Spread, Dempster-Hong / Hurd-Zhou set | S=(100, 96), σ=(0.2, 0.1), q=0.05, r=0.1, ρ=0.5, T=1, K=0.4…4.0. Calls 8.312460732881519, 8.114993760660171, 7.920819775954081, 7.729932490363331, 7.542323895849758, 7.35798429885716, 7.176902356575362, 6.999065115204262, 6.824458050072985, 6.653065107468672; puts 4.86947800209291 … 6.46749708160965 | as listed | QL `testSpreadAndBasketBenchmarks` ("derived from" Choi 2018) | about 1e-12 | RECOMP |
| Spread, Choi set | S=(200, 100), σ=(0.15, 0.3), r=q=0, T=1, K=100 call, ρ = −0.9…0.9 → 23.1398673777858619, 21.9077989170003313, 20.5982705317786383, 19.1954201364940467, 17.6770248596142956, 16.0102190445729207, 14.1425869461427691, 11.9804918293938165, 9.32094392217566181, 5.47927202785675949 | as listed | same | about 1e-12 | RECOMP |
| Spread, Lo set | S=(110, 90), σ=(0.3, 0.2), r=0.05, ρ=0.6, T=1, K=10/20/60 → 16.1049476565509657, 10.9766115516406035, 1.83123363415313212 (T=2..5 and a put set in QL) | as listed | same | about 1e-12 | RECOMP |
| Three-asset spread, Deng-Li-Zhou | S=(150, 60, 50), w=(1, −1, −1), r=0.05, T=0.25, corr [[1,.2,.8],[.2,1,.4],[.8,.4,1]], σ=0.3, K=30..50 → 13.5670355467464869, 10.3469714924350296, 7.65022045034505815, 5.48080150445291903, 3.80525160380840344 (σ=0.6 and an 11-asset set in QL) | as listed | same | about 1e-12 | RECOMP |
| Two-asset Stulz | K=100, r=0.05, T=1, q=0, S=100/100, σ=0.3/0.3, ρ = 0.9/0.7/0.5/0.3/0.1. Min-call 10.898/8.483/6.844/5.531/4.413; max-call 17.565/19.980/21.619/22.932/24.049; min-put 11.369/12.856/13.890/14.741/15.485; max-put 7.339/5.853/4.818/3.967/3.223 | as listed | Firth Oxford spreadsheet + Haug 1998 pp. 56-58 via QL | 1e-3 | HAUG (passes max + min parity) |
| Two-asset Stulz (Haug example) | K=98, S=(100, 105), q=(0.06, 0.09), r=0.05, T=0.5, σ=(0.11, 0.16), ρ=0.63 | max-call 8.0701; max-put 1.2181 | Haug 1998 p. 58 | 1e-3 | HAUG |
| Same with q=0 | — | min-call 4.8177; max-call 11.6323; min-put 2.0376; max-put 0.5731 | Haug VB code via QL | 1e-3 | HAUG (VBA) |
| Three-asset max call | S=40, r=0.05, σ=(0.2, 0.3, 0.5), ρ=0, T=1: K=35 European 8.59, American 8.59; K=40 3.84, 3.84 (further rows in QL) | as listed | Barraquand-Martineau 1995 Tables 2-3 via QL | QL's | IND |
| Three-asset American max call | S=K=100, r=0.05, T=3, σ=0.2, ρ=0 | 18.082 | Tavella 2002 via QL | QL's | IND |
| Two-asset American max call | K=100, r=5%, q=10%, σ=20%, T=3 | per QL | Glasserman 2003 p. 462 via QL `mclongstaffschwartzengine.cpp` | QL's | IND (UNV values) |
| Four-asset basket (Krekel) | S=100, w=0.25, σ=0.4, ρ=0.5, r=q=0, T=5. Calls K=50..150 step 10 → 54.3101760503818554, 47.4811264983728805, 41.5225192321721579, 36.3517843455707421, 31.8768031971830865, 28.0073695445039341, 24.6605295130931736, 21.7625788671709337, 19.2493294434234272, 17.0655419939919533, 15.1640102889333352. ATM ρ sweep (−0.1, 0.1, 0.3, 0.5, 0.8, 0.95) → 17.756916333753729, 21.6920964834602223, 25.029299237118412, 28.0073695445038631, 32.0412264523680363, 33.9186874338078042. σ=(0.05,0.05,0.05,1.0) → 19.4590949762084549; σ=(0.4,0.4,0.4,1.0) → 36.048540687480191; σ=(0.8,0.8,0.8,1.0) put → 56.7772198387342684 | as listed | Krekel et al. 2004, Caldana et al. 2016 via QL | about 1e-12 | RECOMP (internally consistent: 28.00736954450 appears in both sweeps) |
| Seven-asset basket | Milevsky-Posner setup (σ, q, weights, 7×7 correlation in QL), r=0.063. T=0.5: K=80/100/120 → 21.6065524428379092, 3.88986167789384707, 0.0238386363683683114. T=3 → 28.6992602369071967, 13.7425580125613358, 4.45783894060629216 | as listed | Milevsky-Posner 1998, Zhou-Wang 2008 via QL | about 1e-12 | RECOMP |
| Quanto call | K=105, S=100, q=0.04, r=0.08, T=0.5, σ=0.2, foreign rate 0.05, σ_FX=0.10, ρ=0.3 | 5.3280/1.5 = 3.5520 | Haug pp. 105-106 via QL `quantooption.cpp` | 1e-4 | HAUG |
| Quanto put | same | 8.1636 | Haug VBA via QL | 1e-4 | HAUG (VBA) |
| Variance-swap replication | Strikes 50-150 every 5, ATM vol 20%, +1 vol point per 5-point strike decrease | Π_CP = 419.8671, K_var = (20.467)² | DDKZ 1999 Table 1 | as printed | IND |
| Same, QuantLib's version | long, varStrike 0.04, nominal 50000, S=100, q=0, r=0.05, T corrected 0.25 → 0.246575 | 0.04189 | QL `varianceswaps.cpp` | 1e-4 | IND with QL's maturity correction |
| Skewed variance strike | Σ₀=30%, S=100, r=5%, q=0, strikes 10-200: b=0 → (30.01)² exact, (30.00)² approx at 3M; (29.97)², (30.00)² at 1Y. b=0.3 → (30.65)², (30.99)² at 3M; (32.33)², (33.81)² at 1Y | as listed | DDKZ Table 2 | 2 decimals on vol | IND (re-read the PDF: the extraction mangled the layout) |
| Delta-skew variance strike | b=0.3 → (32.64)², (32.93)² at 3M; (34.06)², (34.06)² at 1Y | as listed | DDKZ Table 3 | 2 decimals | IND (same caveat) |
| Flat vol limit | σ=20%, ΔK → 0 | fair variance → 400 (20²); about 402 with skew | DDKZ Fig. 5 | — | IND (identity) |

### Rates, credit and calibration

| Case | Inputs | Value | Source | Tol | Status |
|---|---|---|---|---|---|
| Vasicek a → 0 | r₀=0.05, a=1e-12, σ=0.01, T=1 | exp(−r₀T + σ²T³/6) | QL `shortratemodels.cpp` | 1e-12 | Identity |
| Vasicek ZCB | r₀=0.03, a=1.5e-8, b=0.03, σ=0.01, λ=0, T=5 → 0.86250298709518503; r₀=0.05, b=0.04, σ=0.02, λ=−0.3, T=10: a=0.05 → 0.8382610373371705, a=2.0 → 0.68657658594684234 (15-row table in QL) | as listed | QL 60-digit evaluation | 1e-14 relative | QL-HP |
| Vasicek bond option | r₀=b=0.05, σ=0.02, λ=0.1, expiry 2y, bond 7y, strike 0.9: a=1e-7 → call 0.0061208618684224086, put 0.13114554144413559; a=0.1 → call 0.0015560169600970369, put 0.12618440799746233 | as listed | QL | 1e-13 | QL-HP |
| HW → Ho-Lee, forward-start ZCB call | σ=0.01, strike 0.9, expiry 5y, bond 7→10y, 3% flat: a=1e-10 → 0.02583033167966132; 0.01 → 0.024721072199122764; 0.1 → 0.017614510032769554 (9 rows in QL) | as listed | QL | 1e-13 | QL-HP |
| G2++ ZCB at one-factor limits | r=0.03, σ=0.01, η=0.005, ρ=−0.5, t=1, T=5, x=0.01, y=−0.01: (a=1e-9, b=0.1) 0.88003659072582035; (0.1, 1e-9) 0.89274066161481982; (3.0, 5.0) 0.88573682792113109 (22 rows in QL) | as listed | QL | 1e-14 relative | QL-HP |
| CIR short-expiry bond option | CIR(0.03, 0.04, 0.3, 0.1), bond 1y: expiry 1/52, K=0.90 → call 0.0696854342991965, put 0; expiry 1/365, K=0.97 → call 6.19091004229057e-5, put 8.16319849046085e-4 | as listed | QL, 40-digit non-central χ² | 1e-12 | QL-HP |
| Futures convexity (HW) | quote 94.0, σ=0.015, t=5: (T=5.25, a=0.03) 0.0573037; (5.25, 1e-4) 0.0568627; (5.25, 0) 0.0568611; (5.001, 0.03) 0.0575736; (5.0, 0.03) 0.0575747 | as listed | Kirikos-Novak 1997 via QL `testFuturesConvexityBias` | 1e-7 | IND (UNV against the Risk original) |
| HW calibration | flat 0.04875825; Black vols (1y×5y 11.48%, 2y×4y 11.08%, 3y×3y 10.70%, 4y×2y 10.21%, 5y×1y 10.00%), Jamshidian engine | a=0.0463679, σ=0.00579831; fixed a=0.05 → σ=0.00585835 | QL `testCachedHullWhite` | 1.3e-5 | QL-REG |
| Cached Black cap/floor, swaption | 5% flat, 20y, vol 20%: cap 7% 6.87630307745 / 6.87570026732, floor 3% 2.65796764715 / 2.65812927959; 5y×10y swaption, fixed 6%, 0.036418158579 / 0.036421429684 | as listed | QL `capfloor.cpp`, `swaption.cpp` | 1e-11 / 1e-12 | QL-REG (Black closed form, but schedule-dependent) |
| Bermudan swaption, HW and G2 | HW a=0.048696, σ=0.0058904, 1y×5y: ITM 42.2402 (tree) / 42.2111 (FD); ATM 12.9032 / 12.8879; OTM 2.49758 / 2.44443. G2 ATM 20.0475 / 20.1656 | as listed | QL `bermudanswaption.cpp` | 1e-4 / 5e-3 | QL-REG: no literature cited |
| CDS ISDA engine | trade date 2009-05-21, Markit USD curve in QL, spreads 10/1000 bp, R=0.2/0.4, coupon 1%, notional 1e7. E.g. maturity 2010 / 10 bp / R=0.4 → −97776.11889; 2019 / 1000 bp / R=0.4 → 4042340.999 (20 values) | as listed | Markit via QL `testIsdaEngine` | 1e-6 at-par, else 1e-3 | IND (Markit) |
| CDS accrual rebate | 1e7 at 100 bp, maturity 2014-06-20: trade 2009-03-18 → 24166.67; 03-19 → 0.00; 03-20 → 277.78 | as listed | cdsmodel.com via QL | 0.01 | IND |
| CDS single quote | EUR, 2021-07-26, 67.13 bp, R=0.4, coupon 1%, notional 1e6, maturity 2026-06-20 | NPV −16070.7; accrual 1000 | Markit via QL | 1e-3 | IND |
| CDS mid-point cached | hazard 0.01234, rate 6%, R=0.4, 10Y, coupon 1.20% | NPV 295.0153398; fair spread 0.007517539081 | QL `testCachedValue` | 1e-7 | QL-REG |
| Schwartz-Smith parameters | futures data / Enron data: κ 1.49 / 1.19; σ_χ 28.6% / 15.8%; λ_χ 15.7% / 1.4%; σ_ξ 14.5% / 11.5%; μ*_ξ 1.15% / 1.61%; ρ 0.300 / 0.189; μ_ξ −0.25% / −0.86% (signs garbled in extraction) | parameter set, not a price | Schwartz-Smith 2000 Table 2 | — | IND (UNV signs). Use as golden *inputs*; derive prices from eq. (9) and §3.2 |

### Mountain range values to avoid, and BENCHOP values still to copy

QuantLib's `himalayaoption.cpp` (stored value 5.93632056, strike 101, 1023 Sobol paths) and `everestoption.cpp` (0.75784944) cite no source. They are seeds of QuantLib's own Monte Carlo and **must not enter the golden corpus**. The BENCHOP problem sheet (Appendix B) holds the reference values for six problems: BS European with Greeks, American put and up-and-out call, each at a standard and a challenging parameter set; a discrete proportional dividend; local vol; Heston; Merton; and a two-asset spread. The values sit in a rendered table that text extraction could not read, so they must be copied by hand from the PDF. The parameters the notes recall (standard σ=0.15, r=0.03, T=1; challenging σ=0.01, r=0.10, T=0.25; barrier B=1.25K; Heston κ=2, θ=0.0225, ξ=0.25, ρ=−0.5; Merton λ=0.4, γ=−0.5, δ=0.4) are **unverified** and must be checked against the sheet ([BENCHOP problem sheet](https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/original/benchop.pdf)). BENCHOP-SLV values (SABR-SLV and QLSV at S = 75, 100, 125, calls and double-no-touch) were not extracted either ([BENCHOP-SLV sheet](https://www.it.uu.se/research/scientific_computing/project/compfin/benchop/SLV/benchop_slv_0622.pdf)).

## Mountain ranges, autocalls and correlation swaps have no published oracle

Some gaps are real: nobody has published reference values. Others are citation problems that can be fixed by fetching the paywalled text. The table separates them.

| Product or model | What exists | Recommended oracle |
|---|---|---|
| Mountain ranges (Himalaya, Everest, Atlas, Annapurna) | Quessette 2002 and Overhaus et al. 2007 describe the products; QuantLib's values are internal MC seeds | Degenerate reductions only: one asset → BS; two-asset Everest → Stulz worst-of; ρ = 1 identical assets → forward-starts; Atlas with no removal → basket. Plus Hobson-Laurence-Wang and Deelstra bounds where they apply |
| Autocallables and Phoenix notes | Deng-Mallett-McCann 2011 gives the decomposition but no table | Single-observation reduction (digital + down-and-in put), zero coupon-barrier strip, and an internal high-resolution PDE (WP 33) used as a cross-engine reference, not a golden value |
| Correlation and dispersion swaps | Jacquier-Slaoui, Bossu (no legitimate copy), Draijer thesis | Implied-correlation algebra and multi-asset BS deterministic dispersion vs MC; no golden value |
| Discrete cash dividends (spot-drop model) | No exact closed form. Haug-Haug-Lewis and Vellekoop-Nieuwenhuis tables are paywalled; BENCHOP P2 is proportional, not cash | A fine-grid WP 33 PDE reference, cross-checked against Healy's basket reduction and the zero-strike identity. The escrowed model is a different model, not an approximation of the same one. Transcribe the Vellekoop-Nieuwenhuis tables once fetched |
| Heston barriers and one-touches | No verified closed form (a Lipton eigenfunction approach is recalled but unverified); QuantLib FD values are regressions | PCS replication at ρ = 0, r = q (Carr-Lee) as an exact oracle; Guterding-Boenkost (kbase) for window barriers |
| SABR prices | No published high-precision table | Generate golden values from the exact ρ = 0 Antonov-Spector formula and the CEV limit; BENCHOP-SLV for SABR-SLV |
| Rough Bergomi | No independent table; the kbase papers report their own MC values | H = ½ lognormal-variance reduction, E[V_t] = ξ₀(t), mixing estimator; kbase sparse-grid / Markovian values as soft references |
| SLV exotics | BENCHOP-SLV only (SABR-SLV and QLSV double-no-touch) | L ≡ 1 and Heston-surface tests (already in `testSLVHestonExotics`); BENCHOP-SLV once its values are copied |
| Exposure, EE/EPE and CVA numbers | No open table; Brigo-Masetti §§7-8 tables not extracted; Gregory's appendix numbering unverified | Closed-form normal and forward exposures, the option martingale CVA test, and the Brigo-Masetti strip computed with our HW swaption |
| Quanto beyond one example | Haug's single call/put | Machine-precision ρ = 0 and σ_X = 0 limits |
| Commodity option prices | Schwartz-Smith gives parameters and formulas, not prices | Compute from eq. (9) and §3.2 with Table 2 inputs; Black-76 limits |
| Kou-Wang barriers, Broadie-Jain swaps, Fusai-Abrahams-Sgarra and Fusai-Recchioni discrete barriers, Broadie-Detemple American grid, Linetsky 10-digit Asians, Li-Deng-Zhou tables, Gregory appendix | Tables exist but are paywalled and were not transcribed | Fetch by hand (DOIs above); these are the highest-value manual transcriptions |

Citation gaps that do not block tests remain. Most pre-2008 *Risk* articles have no DOI, and their issue and page numbers are unverified: Dupire, Derman-Kani, Rubinstein-Reiner (×2), Rubinstein (×3), Reiner, Gentle, Bowie-Carr, Kirikos-Novak, Lipton, Vecer, Bos-Vandermark and Giles-Glasserman. The year and pages of Heynen-Kat 1994 conflict between secondary sources. *Managing Energy Price Risk* (Kirk) has no ISBN found. The end pages of Merton 1973, Johnson 1987, Miltersen-Schwartz 1998 and CIR 1985 are missing from Crossref. SSRN downloads and the USYD (Roper) PDF were not fetched from the server. When a golden case cites one of these, it should cite the page Haug or QuantLib gives rather than the magazine issue.

## Conclusion

The literature supports a two-layer strategy, and the second layer matters more than the first. Hard-coding printed numbers buys little beyond Lewis, Kahl-Jäckel, Fang-Oosterlee, Linetsky, BGK, Ju-Zhong, DDKZ, the Markit CDS values and the Haug transcriptions. A sizeable share of the QuantLib numbers that look golden are regressions of one implementation, or recomputations rather than printed values. Many Haug values are approximation-engine outputs, not true prices. Two Haug digital rows and part of his Merton table are simply wrong. A golden YAML that does not record provenance would quietly promote these to references. The identities, by contrast, scale. A small set of them makes the better-tested engines oracles for the harder ones: McDonald-Schroder, Carr-Lee put-call symmetry, Gyöngy, Hull-White/Romano-Touzi mixing, Jamshidian/Henrard and Brigo-Masetti check the American, barrier, LV/SLV, rates and xVA engines against the vanilla, Heston, swaption and exposure engines, including in models where no barrier closed form will ever exist.

For the current branch, the immediate payoff is narrow and concrete. WP 33's P1 lot (early exercise, digitals, discrete dividends) needs Pooley-Vetzal-Forsyth and Giles-Carter for its slope tests, McDonald-Schroder and the Andersen-Lake-Offengenden values for `lcp.hpp`, and Healy plus Haug-Haug-Lewis and Vellekoop-Nieuwenhuis for dividends. Those six references, three of them free, should be ingested first. The ten paywalled tables listed in the gaps section are the only manual fetches that would add independent numbers no identity can replace.
