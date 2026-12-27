import { useMemo, useState } from "react";
import { type ComputeDevice, usePricing } from "@/shared/api";
import type { DayCount } from "./ScriptingMarketFields";
import {
	dateLibraryScript,
	startsOnValuationDate,
} from "./scripting/alignDates";
import type { GreeksChoice } from "./scripting/FuzzyFields";
import { DEFAULT_PRODUCT } from "./scripting/library";
import { useCompileScript } from "./scripting/useCompileScript";
import { useValidateScript } from "./scripting/useValidateScript";
import { parseScriptDiagnostic } from "./scripting/parseScriptDiagnostic";
import type { ScriptModel } from "./scripting/ModelChoice";
import {
	countUnderlyings,
	underlyingsRequest,
	useUnderlyings,
} from "./scripting/underlyings";
import { DEFAULT_HULL_WHITE, hullWhiteRequest } from "./scripting/hullWhite";
import {
	DEFAULT_VARIANCE_REDUCTION,
	varianceReductionRequest,
} from "./scripting/VarianceReductionFields";
import { rateRequest, singleMarket } from "./scripting/marketRequest";

const today = () => new Date().toISOString().slice(0, 10);

/**
 * The scripting page's state: the script and its library product, the
 * market and engine settings, and the pricing and validation they send
 * (POST /price/scripted, POST /price/scripted/validate) and the
 * compilation of its GPU kernels (POST /price/scripted/compile).
 */
export function useScriptingForm() {
	const [product, setProduct] = useState(DEFAULT_PRODUCT);
	const [script, setScript] = useState(() =>
		dateLibraryScript(DEFAULT_PRODUCT, today()),
	);
	const [spot, setSpot] = useState("100");
	const [ratePct, setRatePct] = useState("");
	const [divPct, setDivPct] = useState("0");
	const [volPct, setVolPct] = useState("20");
	const [valuationDate, setValuationDate] = useState(today);
	const [dayCount, setDayCount] = useState<DayCount>("ACT/365F");
	const [fuzzy, setFuzzy] = useState(false);
	const [greeks, setGreeks] = useState<GreeksChoice>("first");
	const [defaultEps, setDefaultEps] = useState("1");
	const [vr, setVr] = useState(DEFAULT_VARIANCE_REDUCTION);
	const [nPaths, setNPaths] = useState("200000");
	const [seed, setSeed] = useState("1");
	const [device, setDevice] = useState<ComputeDevice>(); // unset: the server's default
	const [model, setModel] = useState<ScriptModel>("auto");
	const [ticker, setTicker] = useState("SPY");
	const [hw, setHw] = useState(DEFAULT_HULL_WHITE);
	const [request, setRequest] = useState<Record<string, unknown> | null>(null);
	const underlyings = useUnderlyings();
	const n = useMemo(() => countUnderlyings(script), [script]);
	const market = model !== "black_scholes" && model !== "hull_white";
	// Gamma, vanna and volga are bumps of the GPU's adjoint, which
	// Heston-Hull-White does not have: its greeks are first order.
	const secondOrder = model !== "heston_hull_white";

	const price = usePricing({
		endpoint: request ? "/price/scripted" : null,
		body: request,
		enabled: Boolean(request),
	});
	const validate = useValidateScript();
	const compile = useCompileScript();
	// the request Compile answered: its summary is shown only for that one
	const [compiledFor, setCompiledFor] = useState<string | null>(null);

	const r = price.data;
	const error = price.error ?? validate.error ?? compile.error;
	const diagnostic = useMemo(
		() => (error ? parseScriptDiagnostic(error.message) : null),
		[error],
	);
	const single = singleMarket(market, ticker, spot, divPct, volPct);
	// An event on the valuation date is fixed on the day's spot (issue 514): a
	// library product starts there, its levels struck on today's spot.
	const startsToday = startsOnValuationDate(script, valuationDate);
	// Price's request; Compile sends the same one.
	const body = () => ({
		script,
		model,
		...(n > 1 ? underlyingsRequest(n, market, underlyings) : single),
		...rateRequest(ratePct),
		valuation_date: valuationDate,
		day_count: dayCount,
		fuzzy,
		default_eps: Number(defaultEps),
		greeks_method: greeks === "none" ? "none" : "aad",
		...(greeks === "second" && secondOrder ? { second_order: true } : {}),
		...varianceReductionRequest(vr),
		n_paths: Number(nPaths),
		seed: Number(seed),
		...(device ? { device } : {}),
		...(device && device !== "cpu" ? { rng: "philox" } : {}),
		...hullWhiteRequest(model, hw),
		...(startsToday ? { historical_fixings: {} } : {}),
	});
	const submit = () => setRequest(body());

	return {
		...{ product, setProduct, script, setScript },
		...{ spot, setSpot, ratePct, setRatePct, divPct, setDivPct },
		...{ volPct, setVolPct, valuationDate, setValuationDate },
		...{ dayCount, setDayCount, fuzzy, setFuzzy, greeks, setGreeks },
		...{ defaultEps, setDefaultEps, vr, setVr, nPaths, setNPaths },
		...{ seed, setSeed, device, setDevice, model, setModel },
		...{ ticker, setTicker, hw, setHw, underlyings, n, market, secondOrder },
		...{ price, validate, compile, r, error, diagnostic, submit },
		compileScript: () => {
			const b = body();
			setCompiledFor(JSON.stringify(b));
			compile.mutate(b);
		},
		compiled:
			compile.data && compiledFor === JSON.stringify(body())
				? compile.data
				: undefined,
		validateScript: () =>
			validate.mutate({
				script,
				valuation_date: valuationDate,
				day_count: dayCount,
				start_today: startsToday,
			}),
		pickProduct: (p: typeof DEFAULT_PRODUCT) => {
			setProduct(p);
			setScript(dateLibraryScript(p, valuationDate));
		},
	};
}

export type ScriptingForm = ReturnType<typeof useScriptingForm>;
