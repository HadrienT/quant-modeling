# Link verification for the closed-form references (2026-12-05)

Method. Every DOI below was checked against the Crossref API on 2026-12-05: either the DOI record itself (`https://api.crossref.org/works/<DOI>`) or a `query.bibliographic` search whose top hit matched title, authors, year, journal, volume, issue and pages. arXiv ids were checked against the arXiv API (`export.arxiv.org/api/query?id_list=`), which returns title, authors, journal-ref and DOI. ISBNs were checked against Open Library (`openlibrary.org/isbn/<ISBN>.json`). For free copies, "HTTP 200 PDF" means `curl` fetched a PDF from that URL on this date. In most cases the PDF text was not extracted, so the match to the paper rests on the file name and the host (author or university page). "Search only" means the URL comes from a web-search result and could not be fetched from this server. No DOI, URL or ISBN here was written from memory. Anything that could not be checked is marked **still unverified**. The six notes files were not edited.

Status legend: **verified** = the DOI, ISBN or publisher record matches the citation. **partly** = the record exists but one detail (pages, issue, ISBN or the legitimacy of a free copy) is still open. **still unverified** = no primary record found.

## Q1. Verified DOI / publisher link and free copy for each unverified item

### Takeaway
Almost every journal DOI flagged "from memory" is correct. Five are wrong: McDonald-Schroder 1998, Joshi 2009, Reiss-Wystup 2001, Hobson-Laurence-Wang 2005 (it resolves to a different paper) and, in the rates file, the HJM 1992 DOI, which the notes wrongly report as not resolving. Risk-magazine articles from 1991 to 2007 have no DOI, and their issue and page numbers are mostly still unverified. Risk.net pages exist for Dupire, Lipton, Ren-Madan-Qian, Bergomi and Brockhaus-Long.

### Cited Findings

#### 1. stochastic_vol_jumps_local_vol.md

| Reference | Verified DOI / publisher link | Free copy URL | Correction | Status |
|---|---|---|---|---|
| Heston (1993), RFS 6(2) | https://doi.org/10.1093/rfs/6.2.327 (Crossref: RFS 6(2) 327-343) | none found | none | verified |
| Kahl & Jäckel (2005), "Not-so-complex logarithms in the Heston model", Wilmott | no Crossref record (2005 Wilmott Magazine issues are not in Crossref for this title) | http://www.jaeckel.org/NotSoComplexLogarithmsInTheHestonModel.pdf (HTTP 200 PDF, author's site) | none | partly (no DOI; issue pages unverified) |
| Lord & Kahl, "Complex logarithms in Heston-like models" | https://doi.org/10.1111/j.1467-9965.2010.00416.x (Crossref: Math. Finance 20(4) 671-694, 2010) | SSRN https://doi.org/10.2139/ssrn.1105998 | add pages 671-694 | verified |
| Lewis (2000), *Option Valuation under Stochastic Volatility* | ISBN 978-0-9676372-0-4, Finance Press, Feb 2000 ([Open Library](https://openlibrary.org/isbn/9780967637204)) | none | the financepress.com URL itself was not checked | verified (ISBN) |
| Lewis (2001), SSRN 282110 | https://doi.org/10.2139/ssrn.282110 (Crossref: matching title, Lewis, 2001) | same SSRN page | none | verified |
| Carr & Madan (1999), JCF 2(4) | https://doi.org/10.21314/JCF.1999.043 (Crossref: JCF 2(4) 61-73) | none found | none | verified |
| Fang & Oosterlee (2008), SISC 31(2) | https://doi.org/10.1137/080718061 (Crossref: SIAM J. Sci. Comput. 31(2) 826-848) | (already in notes: ir.cwi.nl, MPRA) | none | verified |
| Hull & White (1987), JF 42(2) | https://doi.org/10.1111/j.1540-6261.1987.tb02568.x (Crossref: 42(2) 281-300) | none found | none | verified |
| Willard (1997), J. Derivatives 5(1) | https://doi.org/10.3905/jod.1997.407982 (Crossref: JoD 5(1) 45-61) | none found | add pages 45-61; the published title says "Derivatives Securities" | verified |
| Merton (1976), JFE 3(1-2) | https://doi.org/10.1016/0304-405X(76)90022-2 (Crossref: 3(1-2) 125-144) | none found | none | verified |
| Bates (1996), RFS 9(1) | https://doi.org/10.1093/rfs/9.1.69 (Crossref: 9(1) 69-107) | none found | none | verified |
| Sepp, "Pricing European-style options under jump diffusion processes with stochastic volatility: applications of Fourier transform" | SSRN https://doi.org/10.2139/ssrn.1412333 (Sepp, posted 2009). The same title appears in Crossref as Kangro, Pärna & Sepp (2004), *Acta et Commentationes Universitatis Tartuensis de Mathematica* 8, 123-133, https://doi.org/10.12697/acutm.2004.08.08 | SSRN | the published version seems to have three authors (Kangro, Pärna, Sepp); check that it is the paper QuantLib cites | partly |
| Hagan, Kumar, Lesniewski & Woodward (2002), "Managing smile risk", Wilmott, Sept. 2002 | no Crossref DOI. Publisher page: https://wilmott.com/?p=3482 (members only) | course copy https://www.maths.univ-evry.fr/pages_perso/crepey/Finance/SABR.pdf (search only; a third-party host, authorisation unknown) | pages 84-108 are confirmed only by citing papers ([search](https://wilmott.com/?p=3482)) | partly |
| Obłój (2008), "Fine-tune your smile" | arXiv:0708.0998 (arXiv API: title and author J. Obloj match). No Crossref DOI for the Wilmott version | https://arxiv.org/abs/0708.0998 | none | partly (Wilmott issue unverified) |
| Paulot (2009) | arXiv:0906.0658 is correct (arXiv API: title and author match). SSRN https://doi.org/10.2139/ssrn.1413649. Published as a chapter in *Large Deviations and Asymptotic Methods in Finance*, Springer Proceedings in Mathematics & Statistics (2015), pp. 37-69, https://doi.org/10.1007/978-3-319-11605-1_2 | https://arxiv.org/abs/0906.0658 | add the 2015 Springer publication | verified |
| Antonov & Spector (2012), "Advanced analytics for the SABR model" | SSRN https://doi.org/10.2139/ssrn.2026350 (SSRN id 2026350) | SSRN page (it blocks automated fetches, so the download was not tested) | none | verified |
| Cox (1996), "The constant elasticity of variance option pricing model", JPM | https://doi.org/10.3905/jpm.1996.015 (Crossref: J. Portfolio Management **23(5)**, 15-17) | none | the issue is **23(5)**, not 23(1); pages 15-17 | verified |
| Schroder (1989), JF 44(1) | https://doi.org/10.1111/j.1540-6261.1989.tb02414.x (Crossref: 44(1) 211-219) | none | none | verified |
| Choi et al., "A Black-Scholes user's guide to the Bachelier model", arXiv:2104.08686 | arXiv API: authors **Choi, Kwak, Tee, Wang** (confirmed); journal-ref *J. Futures Markets* 42(5):959-980, 2022, DOI 10.1002/fut.22315 (from the arXiv metadata, not checked against Crossref). SSRN https://doi.org/10.2139/ssrn.3828310 | https://arxiv.org/abs/2104.08686 | add the JFM 2022 publication | verified (authors); DOI partly |
| Choi, Liu & Seo, "Hyperbolic normal SV model" | https://doi.org/10.1002/fut.21967 (Crossref: JFM 39(2) 186-204) | arXiv 1809.04035 (already in notes) | add 39(2) 186-204 | verified |
| Bergomi (2005), "Smile dynamics II", Risk | No DOI. Publisher page: https://www.risk.net/derivatives/equity-derivatives/1500225/smile-dynamics-ii. EconBiz lists *Risk* 18(10), 67-73 ([search](https://www.risk.net/1500225)). SSRN version: https://doi.org/10.2139/ssrn.1493302 (Crossref, posted 2009) | SSRN 1493302 | add 18(10) 67-73 (secondary source) | partly |
| Gassiat, rBergomi martingale property | https://doi.org/10.1214/19-ECP239 (Crossref: *Electronic Communications in Probability* 24, 2019, "On the martingale property in the rough Bergomi model") | ECP is open access (the arXiv id was not checked) | none | verified (DOI) |
| Dupire (1994), "Pricing with a smile", Risk | No DOI. Publisher page: https://www.risk.net/derivatives/equity-derivatives/1500211/pricing-with-a-smile (Risk.net says it ran in January 1994) | none legitimate (a Scribd copy exists; not recommended) | 7(1) 18-20 is not confirmed by any primary source | partly |
| Derman & Kani (1994), "Riding on a smile", Risk 7(2); GS note "The volatility smile and its implied tree" | none found | none found. The guessed URL emanuelderman.com/wp-content/uploads/1996/06/gs-volatility_smile.pdf returns 404 | lecture notes cite it as Risk 7, p. 32 (secondary) | still unverified |
| Gatheral (2006), *The Volatility Surface* | ISBN 978-0-471-79251-2, Wiley, Aug 2006 ([Open Library](https://openlibrary.org/isbn/9780471792512)) | none | none | verified |
| Gyöngy (1986), PTRF 71 | https://doi.org/10.1007/BF00699039 (Crossref: PTRF 71(4) 501-516) | none | add issue (4) | verified |
| Lee (2004), Math. Finance 14(3) | https://doi.org/10.1111/j.0960-1627.2004.00200.x (Crossref: 14(3) 469-480) | https://www.math.uchicago.edu/~rl/moment.pdf (HTTP 200 PDF, author's UChicago directory) | none | verified |
| Andersen & Piterbarg (2007), "Moment explosions in stochastic volatility models" | https://doi.org/10.1007/s00780-006-0011-7 (Crossref: *Finance and Stochastics* 11(1) 29-50; online 2006) | SSRN https://doi.org/10.2139/ssrn.559481 | add 11(1) 29-50 | verified |
| Roper (2010), "Arbitrage free implied volatility surfaces" | University of Sydney preprint page https://maths.usyd.edu.au/u/pubs/publist/preprints/2010/roper-9.html | https://external.maths.usyd.edu.au/u/pubs/publist/preprints/2010/roper-9.pdf (search only; the USYD host timed out from this server) | none | partly (URL not fetched) |
| Lipton (2002), "The vol smile problem", Risk | No DOI. Publisher page: https://www.risk.net/derivatives/equity-derivatives/1530435/vol-smile-problem | none confirmed | February 2002 and the pages are not confirmed | partly |
| Ren, Madan & Qian (2007), Risk | No DOI. Publisher page: https://www.risk.net/node/1500232. A library record gives *Risk* **20(9), 138-143** ([EconBiz](https://www.econbiz.de/Record/option-pricing-calibrating-pricing-embedded-local-volatility-models-consistently-fitting-vanilla-option-surfaces-pricing-volatility-derivatives/10007797228)) | https://staff.fnwi.uva.nl/a.khedher/winterschool/16RenMadanQian.pdf (HTTP 200 PDF; a winter-school course page, not an author copy) | add 20(9) 138-143 | verified (citation) / partly (copy) |
| Schoutens, Simons & Tistaert (2004), "A perfect calibration! Now what?" | https://doi.org/10.1002/wilm.42820040216 (Crossref: Wilmott 2004(2) 66-78) | none found | add 2004(2) 66-78 | verified |
| Albrecher et al. (2007), "The little Heston trap" | no Crossref record | (already in notes) | none | partly (no DOI exists in Crossref) |
| Andersen & Piterbarg (2010), *Interest Rate Modeling* | Atlantic Financial Press, 2010. The three volumes carry ISBNs 978-0-9844221-0-4, 978-0-9844221-1-1 and 978-0-9844221-2-8 ([Open Library](https://openlibrary.org/isbn/9780984422104)) | none | Open Library does not show which ISBN is which volume. Assume -0-4 = vol. 1 only after checking | partly |

#### 2. model_free_identities_benchmarks.md

| Reference | Verified DOI / publisher link | Free copy URL | Correction | Status |
|---|---|---|---|---|
| Merton (1973), Bell J. 4(1) | https://doi.org/10.2307/3003143 (Crossref: 4(1), first page 141) | none | none (Crossref gives no end page) | verified |
| Breeden & Litzenberger (1978) | https://doi.org/10.1086/296025 (Crossref: J. Business 51(4), first page 621) | none | none | verified |
| Carr & Madan (1998), "Towards a theory of volatility trading" | Reprint chapter: https://doi.org/10.1017/CBO9780511569708.013 (Crossref: *Option Pricing, Interest Rates and Risk Management*, CUP, pp. 458-476) | https://www.next-finance.net/IMG/pdf/Towardsvoltrading.pdf (HTTP 200 PDF; a third-party host, authorisation unknown) | the 1998 Risk Books pages 417-427 are still unverified | partly |
| Carr & Madan (2005), FRL 2(3) | https://doi.org/10.1016/j.frl.2005.04.005 (Crossref: 2(3) 125-130) | none | none | verified |
| Davis & Hobson (2007), Math. Finance 17(1) | https://doi.org/10.1111/j.1467-9965.2007.00291.x (Crossref: 17(1) 1-14) | none | none | verified |
| Roper (2010) | see file 1 | see file 1 | none | partly |
| Lee (2004) | see file 1 | https://www.math.uchicago.edu/~rl/moment.pdf | none | verified |
| Hobson (1998), F&S 2(4) | https://doi.org/10.1007/s007800050044 (Crossref: 2(4) 329-347) | none | none | verified |
| Hobson, Laurence & Wang (2005), QF 5(4) | **https://doi.org/10.1080/14697680500151392** (Crossref: QF 5(4) 329-342) | none | **wrong DOI**: ...151343 is Malevergne, Pisarenko & Sornette (QF 5(4) 379-401) | verified (corrected) |
| Rogers & Shi (1995), JAP 32(4) | https://doi.org/10.2307/3215221 (Crossref: 32(4) 1077-1088) | none | none | verified |
| McDonald & Schroder (1998), JCF 1(3) | **https://doi.org/10.21314/JCF.1998.010** (Crossref: JCF 1(3) 5-13) | none | **wrong DOI**: ...1998.008 returns 404 | verified (corrected) |
| Carr, Ellis & Gupta (1998), JF 53(3) | https://doi.org/10.1111/0022-1082.00048 (Crossref: 53(3) 1165-1190) | (NYU copy already in notes) | none | verified |
| Bowie & Carr (1994), "Static simplicity", Risk | no Crossref record | none | none | still unverified |
| Derman, Ergener & Kani (1995), JoD 2(4) | https://doi.org/10.3905/jod.1995.407927 (Crossref: 2(4) 78-95) | none | none | verified |
| Dupire (1994) | see file 1 | none | none | partly |
| Gyöngy (1986) | see file 1 | none | none | verified |
| Brunick & Shreve (2013), AAP 23(4) | https://doi.org/10.1214/12-AAP881 (Crossref: 23(4) 1584-1628) | https://arxiv.org/abs/1011.0111 (arXiv API: title, authors and journal-ref match) | none | verified |
| Hull & White (1987) | see file 1 | none | none | verified |
| Romano & Touzi (1997) | https://doi.org/10.1111/1467-9965.00038 (Crossref: 7(4) 399-412) | none | none | verified |
| Renault & Touzi (1996), Math. Finance 6(3) | https://doi.org/10.1111/j.1467-9965.1996.tb00117.x (Crossref: 6(3) 279-302) | none | none | verified |
| Merton (1976) | see file 1 | none | none | verified |
| Hagan et al. (2002) | see file 1 | see file 1 | none | partly |
| Cox, Ross & Rubinstein (1979), JFE 7(3) | https://doi.org/10.1016/0304-405X(79)90015-1 (Crossref: 7(3) 229-263) | none | none | verified |
| Hull & White (1990), RFS 3(4) | https://doi.org/10.1093/rfs/3.4.573 (Crossref: 3(4) 573-592) | none | none | verified |
| Leisen & Reimer (1996), AMF 3(4) | https://doi.org/10.1080/13504869600000015 (Crossref: 3(4) 319-346) | none | none | verified |
| Broadie & Detemple (1996), RFS 9(4) | https://doi.org/10.1093/rfs/9.4.1211 (Crossref: 9(4) 1211-1250) | none | none | verified |
| Diener & Diener (2004), Math. Finance 14(2) | https://doi.org/10.1111/j.0960-1627.2004.00192.x (Crossref: 14(2) 271-293) | none | none | verified |
| Joshi (2009), QF 9(2) | **https://doi.org/10.1080/14697680802624955** (Crossref: QF 9(2) 171-176) | SSRN https://doi.org/10.2139/ssrn.928186 | **wrong DOI**: ...2043616 returns 404 | verified (corrected) |
| Joshi (2010), Math. Finance 20(1) | https://doi.org/10.1111/j.1467-9965.2009.00390.x (Crossref: 20(1) 89-103) | SSRN https://doi.org/10.2139/ssrn.976561 | none | verified |
| Rannacher (1984), Numer. Math. 43(2) | https://doi.org/10.1007/BF01390130 (Crossref: 43(2) 309-327) | none | none | verified |
| Pooley, Vetzal & Forsyth (2003), JCF 6(4) | https://doi.org/10.21314/JCF.2003.101 (Crossref: 6(4) 25-40) | https://cs.uwaterloo.ca/~paforsyt/report.pdf (HTTP 200 PDF on Forsyth's Waterloo page; a search result describes it as the June 17, 2002 working version) | none | verified |
| Forsyth & Vetzal (2002), SISC 23(6) | https://doi.org/10.1137/S1064827500382324 (Crossref: 23(6) 2095-2122) | none checked | none | verified |
| Kloeden & Platen (1992) | https://doi.org/10.1007/978-3-662-12616-5 (Crossref: book; ISBN 978-3-662-12616-5) | none | none | verified |
| Talay & Tubaro (1990), SAA 8(4) | https://doi.org/10.1080/07362999008809220 (Crossref: 8(4) 483-509) | none | none | verified |
| Broadie, Glasserman & Kou (1997), Math. Finance 7(4) | https://doi.org/10.1111/1467-9965.00035 (Crossref: 7(4) 325-349) | none | none | verified |
| Broadie, Glasserman & Kou (1999), F&S 3(1) | https://doi.org/10.1007/s007800050052 (Crossref: 3(1) 55-82) | none | none | verified |
| Beaglehole, Dybvig & Zhou (1997), FAJ 53(1) | https://doi.org/10.2469/faj.v53.n1.2057 (Crossref: 53(1) 62-68) | none | none | verified |
| Haug (2007), 2nd ed. | ISBN 978-0-07-138997-6, McGraw-Hill, Dec 2006 ([Open Library](https://openlibrary.org/isbn/9780071389976)) | none | the 2nd edition's imprint date is Dec 2006, cited as 2007 | verified |
| Reiss & Wystup (2001), JoD 9(2) | **https://doi.org/10.3905/jod.2001.319174** (Crossref: JoD 9(2) 41-53) | none | **wrong DOI**: ...319172 is Choi & Marcozzi, "A numerical approach to American currency option valuation". **Title**: the published title is "Computing option price sensitivities using homogeneity and other tricks" | verified (corrected) |
| Broadie & Glasserman (1996), Mgmt Sci 42(2) | https://doi.org/10.1287/mnsc.42.2.269 (Crossref: 42(2) 269-285) | none | none | verified |
| Fournié et al. (1999), F&S 3(4) | https://doi.org/10.1007/s007800050068 (Crossref: 3(4) 391-412) | none | none | verified |
| Giles & Glasserman (2006), "Smoking adjoints", Risk | no Crossref record | the guessed URL people.maths.ox.ac.uk/gilesm/files/risk.pdf returns 404 | none | still unverified |
| Ju (1999), J. Derivatives | https://doi.org/10.3905/jod.1999.319140 (Crossref: JoD 7(2) 31-40) | none | **authors**: Ju, N. & Zhong, R., "An approximate formula for pricing American options", JoD 7(2) 31-40 | verified (corrected) |
| Gao, Huang & Subrahmanyam (2000) | https://doi.org/10.1016/S0165-1889(99)00093-7 (Crossref: JEDC 24(11-12) 1783-1827) | SSRN https://doi.org/10.2139/ssrn.736 (1997 version) | add the venue | verified |
| Demeterfi, Derman, Kamal & Zou (1999), JoD 6(4) | https://doi.org/10.3905/jod.1999.319129 (Crossref: 6(4) 9-32) | none checked | none | verified |
| Zhang (1998), *Exotic Options* | https://doi.org/10.1142/3800 (Crossref: monograph, 1998, ISBN 978-981-02-3482-9) | none | none | verified |
| Kwok (2008), 2nd ed. | https://doi.org/10.1007/978-3-540-68688-0 (Crossref: Springer Finance, 2008) | none | none | verified |
| Fusai & Roncoroni (2008) | https://doi.org/10.1007/978-3-540-49959-6 (Crossref) | none | none | verified |
| Glasserman (2003) | https://doi.org/10.1007/978-0-387-21617-1 (Crossref; series "Stochastic Modelling and Applied Probability") | none | the series is now listed as *Stochastic Modelling and Applied Probability* 53 | verified |
| Clewlow & Strickland (1998), *Implementing Derivatives Models* | ISBN 978-0-471-96651-7, Wiley, 1998 ([Open Library](https://openlibrary.org/isbn/9780471966517)) | none | none | verified |
| Jäckel (2015), "Let's be rational" | https://doi.org/10.1002/wilm.10395 (Crossref: Wilmott 2015(75) 40-53) | http://www.jaeckel.org/LetsBeRational.pdf (HTTP 200 PDF, author's site) | none | verified |

#### 3a. equity_single_asset_exotics.md

| Reference | Verified DOI / publisher link | Free copy URL | Correction | Status |
|---|---|---|---|---|
| Haug, Haug & Lewis (2003) | https://doi.org/10.1002/wilm.42820030514 (Crossref: Wilmott 2003(5) 37-47) | none found | Crossref lists the authors as Lewis, Haug, Haug (metadata order); keep the article's order | verified |
| Bos & Vandermark (2002); Bos, Gairat & Shepeleva (2003); Frishling (2002), Risk | no Crossref record | none | none | still unverified |
| McKean (1965), Industrial Management Review 6(2) | no Crossref record | none | none | still unverified |
| McDonald & Schroder (1998) | https://doi.org/10.21314/JCF.1998.010 (JCF 1(3) 5-13) | none | the notes say "citation not verified": it now is | verified |
| Rubinstein & Reiner (1991), "Breaking down the barriers"; "Unscrambling the binary code", Risk | no Crossref record; no primary source found by search | none | none | still unverified |
| Heynen & Kat (1994), "Partial barrier options", J. Financial Engineering 3(3) | no Crossref record | none | secondary sources disagree: 1994, 3(3) 253-273 vs 1995, 3, 253-274 ([search](https://econpapers.repec.org/RePEc:taf:apmtfi:v:2:y:1995:i:4:p:273-284)) | still unverified |
| Heynen & Kat (1996), "Pricing and hedging power options" | https://doi.org/10.1007/BF02425804 (Crossref: *Financial Engineering and the Japanese Markets* 3(3) 253-261) | none | add issue (3); the notes say "no DOI found" | verified |
| Thompson (2002), "Fast narrow bounds…" | no Crossref record | none | none | still unverified |
| Linetsky (2004), spectral expansions for Asian options | https://doi.org/10.1287/opre.1040.0113 (Crossref: *Operations Research* 52(6) 856-867) | none | the 10-digit table values remain unverified (paywall) | verified (citation) |
| Vecer (2002), "Unified pricing of Asian options", Risk 15(6) | no Crossref record | none | none | still unverified |
| Lord (2006), JCF 10(2) | https://doi.org/10.21314/JCF.2006.144 (Crossref: JCF 10(2) 1-52) | SSRN https://doi.org/10.2139/ssrn.678041 | add pages 1-52 | verified |
| Černý & Kyriakou (2011) | https://doi.org/10.1080/14697680903397667 (Crossref: QF **11(3) 381-389**) | SSRN https://doi.org/10.2139/ssrn.1323252 | add 11(3) 381-389 (online 2010) | verified |
| Kim, Kim, Kim & Wee (2016), BKMS | https://doi.org/10.4134/BKMS.b150283 (Crossref: 53(3) 733-749) | open access status not checked | none | verified |
| Henderson & Wojakowski (2002) | https://doi.org/10.1017/S0021900200022592 (Crossref: *J. Applied Probability* 39(2) 391-394) | SSRN https://doi.org/10.2139/ssrn.293967 | none | verified |
| Rubinstein (1991), "Pay now, choose later"; "Options for the undecided", Risk | no Crossref record | none | none | still unverified |
| Haug (2007) ISBN | 978-0-07-138997-6 confirmed (see file 2). 1st ed.: ISBN 978-0-7863-1240-5, McGraw-Hill ([Open Library](https://openlibrary.org/isbn/9780786312405), listed as 1997) | none | the 1st edition is dated 1997 in Open Library and cited as 1998 | verified |
| Zhang (1998) ISBN | 978-981-02-3482-9 (from the Crossref record of https://doi.org/10.1142/3800) | none | none | verified |
| Kwok (2008) DOI | 10.1007/978-3-540-68688-0 confirmed | none | none | verified |
| Clewlow & Strickland (eds.) (1997), *Exotic Options: The State of the Art* | ISBN 978-0-412-63170-2 per retailers (Schweitzer, Blackwell's: "Exotic Options", Clewlow & Strickland, 256 pp., 1996/97) ([Blackwell's](https://blackwells.co.uk/bookshop/product/Exotic-Options-by-Les-Clewlow-Chris-Strickland/9780412631702)) | none | no source ties the subtitle or the Thomson imprint to this ISBN | partly |

#### 3b. multi_asset_quanto_volatility.md

| Reference | Verified DOI / publisher link | Free copy URL | Correction | Status |
|---|---|---|---|---|
| Kirk (1995), "Correlation in the energy markets" | No DOI. A bibliography gives *Managing Energy Price Risk*, 1st ed., pp. 71-78, London: Risk Publications and Enron ([search](https://www.x-trader.net/wp-content/uploads/2022/02/Correlation-and-Cointegration-in-Energy-Markets.pdf)) | none | pages 71-78 are now confirmed by a secondary source; no ISBN found for the 1995 1st edition | partly |
| Abudurexiti et al., arXiv:2109.05431 | https://doi.org/10.1080/14697688.2024.2414761 (Crossref: *Quantitative Finance* 25(1) 143-160, 2025) | https://arxiv.org/abs/2109.05431 | **authors**: Abudurexiti, N., He, K., Hu, D. & Sayit, H. (arXiv API and Crossref) | verified |
| Hurd & Zhou (2010), arXiv version | DOI 10.1137/090750421 confirmed (SIAM J. Financial Math. 1(1) 142-157) | the arXiv id was not checked | add issue (1) | partly |
| Johnson (1987), JFQA 22(3) | https://doi.org/10.2307/2330963 (Crossref first page 277 only) | none | end page still unverified | partly |
| Ouwehand & West (2006), "Pricing rainbow options", Wilmott | no Crossref record | none | none | still unverified |
| Rubinstein, "Somewhere over the rainbow", Risk | no Crossref record | none | none | still unverified |
| Tavella (2002), *Quantitative Methods in Derivatives Pricing* | ISBN 978-0-471-39447-1, Wiley, Apr 2002 ([Open Library](https://openlibrary.org/isbn/9780471394471)) | none | none | verified |
| Gentle (1993), "Basket weaving", Risk | no Crossref record; no search hit | none | none | still unverified |
| Brigo, Mercurio, Rapisarda & Scotti (2004) | https://doi.org/10.1088/1469-7688/4/1/001 (Crossref: QF 4(1) 1-16). SSRN https://doi.org/10.2139/ssrn.268433 (Crossref: 2001, titled "…for basket-options **simulation**") | (Imperial PDF already in notes) | journal details confirmed; the SSRN title differs | verified |
| Bae, Kang & Kim (2011), JFM 31(9) | https://doi.org/10.1002/fut.20508 (Crossref: 31(9) 830-854, "Pricing basket and Asian options under the jump-diffusion process") | none | add title and DOI | verified |
| Quessette (2002), "New products, new risks", Risk | no Crossref record | none | none | still unverified |
| Reiner (1992), "Quanto mechanics", Risk | no Crossref record; cited on the Wilmott forum ([forum](https://forum.wilmott.com/viewtopic.php?p=467043)) | none | 5(3) 59-63 unconfirmed | still unverified |
| Derman, Karasinski & Wecker (1990), GS note | none | none | none | still unverified |
| Haug ISBN | 978-0-07-138997-6 confirmed | none | none | verified |
| Carr & Madan (1998), first venue | reprint DOI confirmed (see file 2) | next-finance.net copy (third-party) | the Risk Books 1998 pages are still unverified | partly |
| Swishchuk (2004), Wilmott | no Crossref record for the 2004 article (Crossref lists only later Swishchuk Wilmott papers) | none | none | still unverified |
| Brockhaus & Long (2000), "Volatility swaps made simple", Risk | No DOI. Publisher page: https://www.risk.net/node/1530370. January 2000 is confirmed by a citing reference list | none | 13(1) 92-95 is still unconfirmed | partly |
| Carr & Lee, "Robust replication of volatility derivatives", journal | SSRN https://doi.org/10.2139/ssrn.1108429 confirmed; no journal version found in Crossref | (Imperial copy already in notes) | none | still unverified (journal) |
| Jacquier & Slaoui, journal version | only SSRN https://doi.org/10.2139/ssrn.998924 and arXiv:1004.0125 (arXiv API: title and authors match, no journal-ref) | arXiv | none | still unverified (journal) |
| Bossu (2007), Dresdner Kleinwort working paper | no record | none | none | still unverified |
| arXiv:2510.20047 | arXiv API: **Gebresilassie, S., Gebreslasie, M. & Lin, M.**, "Pricing Generalized Dispersion Swap for Multi-Asset Stochastic Volatility Models" | https://arxiv.org/abs/2510.20047 | add the authors | verified |

#### 3c. rates_short_rate_hybrids.md

| Reference | Verified DOI / publisher link | Free copy URL | Correction | Status |
|---|---|---|---|---|
| Heath, Jarrow & Morton (1992), Econometrica 60(1) | **https://doi.org/10.2307/2951677 does resolve** (Crossref: Econometrica 60(1), first page 77) | none | the notes say this DOI did NOT resolve: wrong, it is correct | verified |
| Kirikos & Novak (1997), "Convexity conundrums", Risk | no Crossref record | none | none | still unverified |
| Piterbarg & Renedo, Eurodollar futures convexity in SV models | https://doi.org/10.21314/JCF.2006.154 (Crossref: JCF 9(3) 71-94, 2006) | SSRN https://doi.org/10.2139/ssrn.610223 | none | verified |
| Henrard (2003), explicit bond option formula in HJM one-factor | https://doi.org/10.1142/S0219024903001785 (Crossref: IJTAF 6(1) 57-72, "Explicit bond option formula in Heath-Jarrow-Morton one factor model") | SSRN https://doi.org/10.2139/ssrn.434860 ("…bond option and swaption formula…") | the journal title drops "and swaption" | verified |
| Andersen & Piterbarg (2010) | see file 1 (three ISBNs, Atlantic Financial Press) | none | none | partly |
| Brigo & Mercurio (2006) ISBN 978-3-540-22149-4 | confirmed ([Open Library](https://openlibrary.org/isbn/9783540221494)) | none | none | verified |

#### 3d. fx_commodity_credit_xva.md

| Reference | Verified DOI / publisher link | Free copy URL | Correction | Status |
|---|---|---|---|---|
| Bates (1988), put-call symmetry origin | no Crossref record for a 1988 PCS paper | none | none | still unverified |
| Reiner (1992) | see 3b | none | none | still unverified |
| arXiv:2108.01881 | arXiv API: **Binkowski, K., He, P., Kordzakhia, N. & Shevchenko, P.**, "On the parameter estimation in the Schwartz-Smith's two-factor model"; journal-ref *Communications in Computer and Information Science* vol. 1150 (2019) | https://arxiv.org/abs/2108.01881 | add the authors | verified |
| Miltersen & Schwartz (1998), end page | DOI 10.2307/2331377 confirmed (Crossref first page 33 only) | none | end page 59 still open | partly |
| CIR (1985), end page | DOI 10.2307/1911242 confirmed (Crossref first page 385 only) | none | end page 407 still open | partly |
| Clewlow & Strickland (2000), *Energy Derivatives* | ISBN 978-0-9538896-0-0, Lacima Group, Aug 2000 ([Open Library](https://openlibrary.org/isbn/9780953889600)) | none | the publisher is "Lacima Group" (the notes say Lacima Publications) | verified |
| O'Kane & Turnbull (2003), Lehman | no Crossref record | none | none | still unverified |
| O'Kane (2008), whole-book DOI | https://doi.org/10.1002/9781119201960 exists (Crossref: *Modelling Single-name and Multi-name Credit Derivatives*, ISBN 978-0-470-51928-8) | none | no longer inferred: the record exists | verified |
| JPMorgan (2001) par CDS approximation; White (OpenGamma) ISDA note | not searched further | none | none | still unverified |
| Brigo & Masetti, "Risk neutral pricing of counterparty risk" | Book: Pykhtin (ed.), *Counterparty Credit Risk Modelling*, Risk Books, Dec 2005, ISBN 978-1-904339-76-2 ([Open Library](https://openlibrary.org/isbn/9781904339762)). Related SSRN: https://doi.org/10.2139/ssrn.717344 (Brigo & Masetti 2005, "A formula for interest rate swaps valuation under counterparty risk in presence of netting") | (Imperial PDF already in notes) | that this chapter is in that book is not confirmed by a primary record | partly |
| Brigo & Pallavicini, counterparty risk with rates/default correlation | Book chapter: https://doi.org/10.1201/9781584889267.ch4 (Crossref: "Counterparty risk pricing under correlation between default and interest rates", Chapman & Hall/CRC Financial Mathematics series, 2007, pp. 63-81). SSRN: https://doi.org/10.2139/ssrn.926067 | (Imperial PDF already in notes) | the "journal version" is a 2007 book chapter | verified |
| Brigo, Capponi & Pallavicini (2014) | DOI 10.1111/j.1467-9965.2012.00520.x confirmed (Crossref: Math. Finance 24(1) 125-146) | arXiv not checked | the issue is (1) | verified |
| Gregory (2020), *The xVA Challenge*, 4th ed. | https://doi.org/10.1002/9781119508991 (Crossref monograph, 2020, ISBN 978-1-119-50897-7) | none | add the 4th edition DOI | verified |

### Inferences
- The "DOI from memory" tags in file 2 can be cleared for every item except the four corrected ones.
- Pre-2003 Wilmott and all Risk magazine articles have no Crossref DOIs. For those the risk.net node URL is the most stable paid link.
- Free copies on third-party hosts (next-finance.net, univ-evry course pages, the UvA winter-school page) are reachable, but their authorisation is unknown. Before ingestion, prefer the author pages (jaeckel.org, math.uchicago.edu/~rl, cs.uwaterloo.ca/~paforsyt), arXiv and SSRN.

### Gaps
- Issue and page numbers of the Risk articles (Dupire 1994, Derman-Kani 1994, Rubinstein-Reiner 1991 ×2, Rubinstein 1991 ×3, Reiner 1992, Gentle 1993, Bowie-Carr 1994, Kirikos-Novak 1997, Lipton 2002, Vecer 2002, Bos-Vandermark 2002, Giles-Glasserman 2006): the Risk.net archive is paywalled and no primary table of contents was reachable.
- No ISBN for *Managing Energy Price Risk* 1st ed. (1995) was found.
- The USYD host (Roper) timed out from this server, so that PDF is confirmed by search only.
- SSRN blocks automated fetches: SSRN ids are confirmed through Crossref's 10.2139 records, but the downloads were not tested.
- Most downloaded PDFs (jaeckel.org, uchicago, waterloo) were not text-extracted. No PDF text tool is installed. The match rests on the file name, the host and the search snippets.

## Q2. Citation details in the notes that are wrong

### Takeaway
There are four wrong DOIs (one of them points to a different paper), one false "did not resolve" claim (HJM), one wrong issue number (Cox 1996), and a few author or title details to fix.

### Cited Findings
- McDonald & Schroder (1998): the DOI is 10.21314/JCF.1998.010, not .008 — [Crossref](https://api.crossref.org/works/10.21314/jcf.1998.010)
- Joshi (2009): the DOI is 10.1080/14697680802624955, not 10.1080/14697680802043616 — [Crossref](https://api.crossref.org/works/10.1080/14697680802624955)
- Reiss & Wystup (2001): the DOI is 10.3905/jod.2001.319174. The notes' 10.3905/jod.2001.319172 is Choi & Marcozzi. The published title is "Computing Option Price Sensitivities Using Homogeneity and Other Tricks" — [Crossref](https://api.crossref.org/works/10.3905/jod.2001.319174)
- Hobson, Laurence & Wang (2005): the DOI is 10.1080/14697680500151392. The notes' ...151343 is Malevergne et al. — [Crossref](https://api.crossref.org/works/10.1080/14697680500151392)
- HJM (1992): 10.2307/2951677 resolves to the HJM paper (Econometrica 60(1) 77), contrary to rates_short_rate_hybrids.md line 54 — [Crossref](https://api.crossref.org/works/10.2307/2951677)
- Cox (1996): J. Portfolio Management **23(5)** 15-17, not 23(1) — [Crossref](https://api.crossref.org/works/10.3905/jpm.1996.015)
- Ju (1999): the authors are Ju & Zhong, JoD 7(2) 31-40 — [Crossref](https://api.crossref.org/works/10.3905/jod.1999.319140)
- Abudurexiti et al.: the authors are Abudurexiti, He, Hu & Sayit (not "Hu, Sayit and others"); published in QF 25(1) 143-160 (2025) — [Crossref](https://api.crossref.org/works/10.1080/14697688.2024.2414761)
- Choi et al. (Bachelier guide): the author list Choi, Kwak, Tee, Wang is correct; published in JFM 42(5) 959-980 (2022) — [arXiv API](https://export.arxiv.org/api/query?id_list=2104.08686)
- Clewlow & Strickland (2000): the publisher is Lacima Group — [Open Library](https://openlibrary.org/isbn/9780953889600)
- Heynen & Kat (1996): it has a DOI, 10.1007/BF02425804, and the issue is 3(3) — [Crossref](https://api.crossref.org/works/10.1007/BF02425804)
- Brigo & Pallavicini: the "journal version" is a 2007 CRC book chapter, pp. 63-81 — [Crossref](https://api.crossref.org/works/10.1201/9781584889267.ch4)
- Glasserman (2003): Crossref lists the series as *Stochastic Modelling and Applied Probability* (the notes say Applications of Mathematics 53; both names refer to the same Springer series renamed) — [Crossref](https://api.crossref.org/works/10.1007/978-0-387-21617-1)
- Haug 1st ed.: Open Library dates the ISBN 0-7863-1240-8 edition 1997, while the notes cite it as 1998 — [Open Library](https://openlibrary.org/isbn/9780786312405)

### Inferences
- The Glasserman series naming and the Haug 1997/1998 dating are cosmetic. The DOI errors would send a reader to the wrong paper and should be fixed first.

### Gaps
- Heynen & Kat (1994) year and pages: secondary sources conflict, and no primary record was found.
- The end pages of Merton (1973), Johnson (1987), Miltersen-Schwartz (1998) and CIR (1985) are not in Crossref, so they could not be checked.
