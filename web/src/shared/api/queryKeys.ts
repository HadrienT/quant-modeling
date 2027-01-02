/**
 * Hierarchical cache-key factory — blueprint WP 02 §3, dependencies.md §3.3.
 * Never write a literal key array in a component. Invalidations reference these.
 *
 * Concrete case (WP 09): pricing a portfolio invalidates its positions, its
 * risk summary and its VaR — but NOT the market surfaces.
 */

export const queryKeys = {
	health: () => ["health"] as const,

	session: () => ["session"] as const,

	market: {
		all: () => ["market"] as const,
		tickers: (market?: string, withOptions = false) =>
			[
				"market",
				"tickers",
				market ?? "all",
				withOptions ? "options" : "any",
			] as const,
		markets: () => ["market", "markets"] as const,
		fxOverview: (base: string, quote: string) =>
			["market", "fx", "overview", base, quote] as const,
		fxHistory: (base: string, quote: string, years: number) =>
			["market", "fx", "history", base, quote, years] as const,
		fxCorrelation: (key: string) =>
			["market", "fx", "correlation", key] as const,
		history: (ticker: string, range: string) =>
			["market", "history", ticker, range] as const,
		rawIvSurface: (ticker: string) =>
			["market", "iv-surface-raw", ticker] as const,
		deltaSurface: (ticker: string) =>
			["market", "delta-surface", ticker] as const,
		cleanedIvSurface: (ticker: string) =>
			["market", "iv-surface-cleaned", ticker] as const,
		localVolSurface: (ticker: string) =>
			["market", "local-vol-surface", ticker] as const,
		ratesOverview: (currency: string, forwardPeriodYears: number) =>
			["market", "rates", "overview", currency, forwardPeriodYears] as const,
		ratesHistory: (currency: string, seriesId: string, years: number) =>
			["market", "rates", "history", currency, seriesId, years] as const,
	},

	marketMaking: {
		status: () => ["market-making", "status"] as const,
		days: () => ["market-making", "days"] as const,
		minutes: (day: string | null) => ["market-making", "minutes", day] as const,
		fills: (day: string | null, days: number) =>
			["market-making", "fills", day, days] as const,
		calibration: (day: string | null) =>
			["market-making", "calibration", day] as const,
	},

	credit: {
		all: () => ["credit"] as const,
		spreads: (recovery: number) => ["credit", "spreads", recovery] as const,
		spreadHistory: (seriesId: string, years: number) =>
			["credit", "spread-history", seriesId, years] as const,
		companies: () => ["credit", "companies"] as const,
		fundamentals: (ticker: string, frequency: string) =>
			["credit", "fundamentals", ticker, frequency] as const,
		structural: (ticker: string) => ["credit", "structural", ticker] as const,
	},

	xva: {
		portfolios: () => ["xva", "portfolios"] as const,
		nettingSet: (request: unknown) => ["xva", "netting-set", request] as const,
		portfolio: (request: unknown) => ["xva", "portfolio", request] as const,
		portfolioSensitivities: (request: unknown) =>
			["xva", "portfolio-sensitivities", request] as const,
		sensitivities: (request: unknown) =>
			["xva", "sensitivities", request] as const,
	},

	frtb: {
		portfolios: () => ["frtb", "portfolios"] as const,
		capital: (request: unknown) => ["frtb", "capital", request] as const,
	},

	rates: {
		quotes: (setId: string) => ["rates", "quotes", setId] as const,
		curves: (quotes: unknown) => ["rates", "curves", quotes] as const,
	},

	pricing: {
		all: () => ["pricing"] as const,
		option: (endpoint: string, params: unknown) =>
			["pricing", endpoint, params] as const,
		devices: () => ["pricing", "devices"] as const,
		convergence: (path: string, params: unknown) =>
			["pricing", "convergence", path, params] as const,
	},

	portfolio: {
		all: () => ["portfolio"] as const,
		list: () => ["portfolio", "list"] as const,
		detail: (id: string) => ["portfolio", "detail", id] as const,
		risk: (id: string) => ["portfolio", "risk", id] as const,
		var: (id: string, confidence: number, horizon: number) =>
			["portfolio", "var", id, confidence, horizon] as const,
		stress: (id: string) => ["portfolio", "stress", id] as const,
		snapshot: (ledger: string) => ["portfolio", "snapshot", ledger] as const,
		ledgerStress: (ledger: string) =>
			["portfolio", "ledger-stress", ledger] as const,
		varTask: (id: string | null) => ["portfolio", "var-task", id] as const,
		history: (ledger: string, window: string) =>
			["portfolio", "history", ledger, window] as const,
		demos: () => ["portfolio", "demos"] as const,
		scriptQuote: (request: string) =>
			["portfolio", "script-quote", request] as const,
		rateFxQuote: (draft: string, date: string) =>
			["portfolio", "rate-fx-quote", draft, date] as const,
		counterpartyExamples: () => ["portfolio", "counterparty-examples"] as const,
		close: (ticker: string, date: string) =>
			["portfolio", "close", ticker, date] as const,
	},

	backtest: {
		all: () => ["backtest"] as const,
		universe: () => ["backtest", "universe"] as const,
		strategy: (request: unknown, family: string | null = null) =>
			["backtest", "strategy", request, family] as const,
		reports: () => ["backtest", "report"] as const,
		report: (request: unknown, family: string | null = null) =>
			["backtest", "report", request, family] as const,
		script: (request: unknown, family: string | null = null) =>
			["backtest", "script", request, family] as const,
		optionHistory: () => ["backtest", "options", "history"] as const,
		task: (id: string | null) => ["backtest", "task", id] as const,
		validation: (request: unknown, family: string | null = null) =>
			["backtest", "validation", request, family] as const,
		/** the account's research families (issue 736), and what is under */
		families: () => ["backtest", "families"] as const,
		defaultFamily: (user: string | null) =>
			["backtest", "families", "default", user] as const,
		familyTrials: (id: string | null) =>
			["backtest", "families", "trials", id] as const,
	},

	site: {
		/** the pages hidden from visitors, as everyone reads them */
		pages: () => ["site", "pages"] as const,
		/** the same, with who changed them last (administrators only) */
		adminPages: () => ["site", "pages", "admin"] as const,
		/** quant-trading's paper portfolios (administrators only) */
		paper: () => ["site", "paper"] as const,
		/** the exotic desk's evening report */
		desk: () => ["site", "desk"] as const,
	},
} as const;
