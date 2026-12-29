import type { z } from "zod";
import type { PricingPath } from "@/shared/api/pricing";

/**
 * Product families, shared by the hand-written pricers and the script
 * library: the list groups products by what they are, not by how they are
 * priced.
 */
export type ProductCategory =
	| "vanilla"
	| "barrier"
	| "path"
	| "choice"
	| "cliquet"
	| "note"
	| "volatility"
	| "multi"
	| "fx"
	| "commodity"
	| "fixed-income";

/** A product of the script library, as scripted.gen.json describes it. */
export type ScriptedProduct = {
	slug: string;
	title: string;
	category: string;
	underlyings: number;
	sources: string[];
	summary: string;
	params: {
		name: string;
		default: number;
		unit: "percent" | "amount" | "number" | "side";
		label: string;
	}[];
	script: string;
	/** The models whose second greeks run integrates the thresholds instead of
	 * smoothing them (`greeks-preintegrated` in the script's header). */
	preintegrated?: ("heston" | "slv")[];
	/** Payment currency of a quanto: one underlying listed in another
	 * currency, priced on `underlyings` with `currency`. */
	quanto?: string;
	/** "rates": no stock -- priced on the chosen currency's government curve
	 * (Hull-White fitted to it). */
	market?: "rates";
	/** "sofr" (rates only): the USD SOFR curve of the traded swaps, Hull-White
	 * calibrated to the traded swaptions -- swaps and swaptions. Absent: the
	 * chosen currency's government curve. */
	curve?: "sofr";
	/** the script's length, in years: the default of its maturity field */
	maturity?: number;
	/** its dates by role (term_schedule.describe, WP 36): the observation
	 * schedules between its start and its end, their shared tenor, and its
	 * own dated events. Absent for a rates product. */
	schedule?: {
		observation_schedules: number;
		observation_frequency: string | null;
		event_dates: number;
	};
	/** which method prices it in which start case (api/app/method_coverage.py,
	 * WP 36 D4-D5): the reason a method does not, on a market or on typed
	 * inputs, null when it does; the models it prices under when not all */
	methods: Record<"analytic" | "pde" | "mc", MethodCoverage>;
	/** the method it opens on: the PDE when it covers it, else Monte Carlo */
	defaultMethod: "pde" | "mc";
};

export type StartCase = "now" | "later" | "already";

export type MethodCoverage = Record<
	StartCase,
	{ market: string | null; typed: string | null }
> & { models?: string[] };

/** Per-field overrides of what zodFields derives from a schema. */
export type FieldOverride = {
	label?: string;
	unit?: string;
	group?: "contract" | "market" | "engine";
	step?: number;
	/** a ticker chosen from the database's markets (one, or one per
	 * underlying: `count`, kept as a comma-separated list) */
	widget?: "ticker" | "tickers" | "assets" | "date" | "dates";
	count?: number;
	/** an enum's options as the page names them */
	optionLabels?: Record<string, string>;
	/** a short explanation under the field */
	hint?: string;
	/** shown only when this holds of the form's values (still validated) */
	when?: (values: Record<string, unknown>) => boolean;
};

export type EngineKey = "analytic" | "mc" | "binomial" | "trinomial" | "pde";

export type GreekName = "delta" | "gamma" | "vega" | "theta" | "rho";

export type EngineOption =
	"paths" | "seed" | "steps" | "bridge" | "antithetic" | "epsilon";

export type EngineCapability = {
	key: EngineKey;
	label: string;
	/** MC-only knobs surface under the engine when selected (WP 07 §3). */
	options?: readonly EngineOption[];
	/** why it cannot price the form's values (greyed with it), null when it
	 * can: never replaced by another engine (WP 36 D4) */
	unavailable?: (values: Record<string, unknown>) => string | null;
};

export type ProductDescriptor = {
	key: string;
	category: ProductCategory;
	label: string;
	/** false = shown greyed with `disabledReason` on hover (WP 07 §1). */
	enabled: boolean;
	disabledReason?: string;
	/** zod schema: fields, bounds, defaults. Drives the whole form (WP 07 §2). */
	schema: z.ZodType;
	/** default values, in UI units (vol/rate as %). */
	defaults: Record<string, unknown>;
	engines: EngineCapability[];
	/** the engine the product opens on; absent, the first */
	defaultEngine?: EngineKey;
	/**
	 * The engine a portfolio's daily mark uses when it is none of the site's
	 * (the American's binomial tree, kept in the API for that): the mark is
	 * recomputed for every day of a history. Never offered on the site.
	 */
	markEngine?: EngineKey;
	/**
	 * Pricing route, typed from the OpenAPI paths — undefined for a
	 * doc-only catalog entry with no backend at all yet (a product that
	 * exists on the Products reference page but was never wired past the
	 * roadmap's "stop adding payoffs" line). `enabled` is always false
	 * when this is undefined, so ResultsPanel never has to call it.
	 */
	endpoint?: PricingPath;
	/** → productDocs (shared/products/docs.ts). */
	docKey?: string;
	greeks: GreekName[];
	/** labels / units / groups for fields zodFields cannot name itself. */
	fields?: Record<string, FieldOverride>;
	/** set for a product of the script library: its template. */
	scripted?: ScriptedProduct;
	/**
	 * The Monte-Carlo engine can run on the GPU (blueprint WP 19): the request
	 * takes `device` and `rng`. Grows lot by lot as engines are ported.
	 */
	gpu?: boolean;
	/** map UI-unit form values to the API request body (units converted at the edge). */
	toRequest: (values: Record<string, unknown>, engine: EngineKey) => unknown;
};
