import { lazy } from "react";
import {
	createRootRoute,
	createRoute,
	createRouter,
	redirect,
} from "@tanstack/react-router";
import { z } from "zod";
import { NAV_PAGES } from "@/shared/config";
import { AppLayout } from "./layout/AppLayout";
import { RouteError } from "./layout/RouteError";
import { NotFound } from "./layout/NotFound";

/**
 * Code-based routing (TanStack Router, ADR-007). One lazy module per route.
 * Search params are validated by zod and typed end to end — a pricing session,
 * a ticker + surface tab, a backtest config all become shareable URLs.
 *
 * ADR-004 guard rail: until a page is migrated, its legacy component is mounted
 * here unchanged, so the app is never broken.
 */

const rootRoute = createRootRoute({
	component: AppLayout,
	errorComponent: RouteError,
	notFoundComponent: NotFound,
});

// ── Home ─────────────────────────────────────────────────────────────────
const HomePage = lazy(() => import("@/features/home/HomePage"));
const indexRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/",
	component: HomePage,
});

// ── Strategies ───────────────────────────────────────────────────────────
const StrategiesPage = lazy(
	() => import("@/features/strategies/StrategiesPage"),
);
const visualizeRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/visualize",
	validateSearch: z.object({ s: z.string().optional() }).parse,
	component: StrategiesPage,
});

// ── Market ───────────────────────────────────────────────────────────────
const MarketPage = lazy(() => import("@/features/market/MarketPage"));
const marketRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/market",
	validateSearch: z.object({
		tab: z.enum(["prices", "vol", "rates", "fx"]).default("prices"),
		ticker: z.string().optional(),
		surface: z.enum(["raw", "cleaned", "localvol"]).optional(),
		ccy: z.enum(["USD", "EUR", "GBP", "CHF", "JPY"]).optional(),
		market: z
			.enum(["SP500", "CAC40", "DAX", "FTSE100", "NIKKEI225"])
			.optional(),
		base: z.enum(["USD", "EUR", "GBP", "JPY", "CHF"]).optional(),
		quote: z.enum(["USD", "EUR", "GBP", "JPY", "CHF"]).optional(),
	}).parse,
	component: MarketPage,
});

// ── Rates derivatives (former page) ───────────────────────────────────────
// The /rates page is gone: its swap and swaption are products of the pricing
// workbench, its traded curve a section of the Market page's Rates tab. Old
// links land on the swap.
const ratesRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/rates",
	beforeLoad: () => {
		throw redirect({ to: "/price", search: { product: "swap" } });
	},
});

// ── Credit ───────────────────────────────────────────────────────────────
// Page at /credit; its API lives under /api/credit/*, so the dev proxy and
// nginx need no new prefix and never shadow the page.
const CreditPage = lazy(() => import("@/features/credit/CreditPage"));
const creditRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/credit",
	validateSearch: z.object({
		tab: z.enum(["spreads", "companies"]).default("spreads"),
		ticker: z.string().optional(),
		freq: z.enum(["annual", "quarterly"]).optional(),
		recovery: z.number().min(0).max(0.9).optional(),
	}).parse,
	component: CreditPage,
});

// ── FRTB ─────────────────────────────────────────────────────────────────
// Page at /frtb; its API lives under /api/frtb/*.
const FrtbPage = lazy(() => import("@/features/frtb/FrtbPage"));
const frtbRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/frtb",
	validateSearch: z.object({
		portfolio: z.enum(["desk", "rates", "credit", "equity"]).optional(),
		rules: z.enum(["BASEL", "EU", "EU_RELIEF", "UK", "US"]).optional(),
	}).parse,
	component: FrtbPage,
});

// ── xVA ──────────────────────────────────────────────────────────────────
// Page at /xva; its API lives under /api/xva/*, like the credit page's.
const XvaPage = lazy(() => import("@/features/xva/XvaPage"));
const XVA_RATING = z.enum(["AAA", "AA", "A", "BBB", "BB", "B", "CCC"]);
const xvaRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/xva",
	validateSearch: z.object({
		portfolio: z
			.enum([
				"single_swap",
				"bought_swaption",
				"sold_swaption",
				"directional",
				"balanced",
				"bermudan",
				"cancellable",
				"scripted_swap",
				"fx_forward",
				"cross_currency",
				"cross_currency_floating",
				"cross_currency_resets",
				"two_currencies",
				"custom",
			])
			.optional(),
		cpty: XVA_RATING.optional(),
		own: XVA_RATING.optional(),
		csa: z.enum(["none", "vm", "im"]).optional(),
		margin: z.enum(["auto", "regression"]).optional(),
		wwr: z.number().min(-30).max(30).optional(),
		funding: z.number().min(0).max(1000).optional(),
		paths: z.number().int().min(1000).max(50000).optional(),
		threshold: z.number().min(0).max(1e9).optional(),
		mta: z.number().min(0).max(1e9).optional(),
		mpor: z.number().int().min(1).max(60).optional(),
		leverage: z.boolean().optional(),
		two_curves: z.boolean().optional(),
		flows: z.enum(["withheld", "paid", "only_bank_pays"]).optional(),
		script: z.string().max(8000).optional(),
		tab: z
			.enum(["exposure", "adjustments", "capital", "sensitivities"])
			.optional(),
	}).parse,
	component: XvaPage,
});

// ── Pricing ──────────────────────────────────────────────────────────────
const PricingPage = lazy(() => import("@/features/pricing/PricingPage"));
const priceRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/price",
	validateSearch: z.object({
		product: z.string().optional(),
		engine: z.string().optional(),
		p: z.string().optional(), // encoded params
		compare: z.string().optional(),
		// a model scenario's edited parameters (issue 402), encoded
		ov: z.string().optional(),
		device: z.enum(["cpu", "gpu", "auto"]).optional(),
		// the Diagnostics section open (WP 28, lot U3)
		diag: z.boolean().optional(),
		// gamma, vanna and volga asked of a script (issue 430)
		so: z.boolean().optional(),
	}).parse,
	component: PricingPage,
});

// ── Simulation ───────────────────────────────────────────────────────────
const SimulationPage = lazy(
	() => import("@/features/simulation/SimulationPage"),
);
const simulationRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/simulation",
	component: SimulationPage,
});

// ── Payoff scripting (preview of the WP 16 language) ──────────────────────
// Not under /price/* — same dev-proxy reason as the Dated Asian route above.
const ScriptingPreview = lazy(
	() => import("@/features/pricing/ScriptingPreview"),
);
const scriptingRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/scripting",
	component: ScriptingPreview,
});

// ── Products (reference) ─────────────────────────────────────────────────
const ProductsPage = lazy(() => import("@/features/products/ProductsPage"));
const productsRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/products",
	validateSearch: z.object({ product: z.string().optional() }).parse,
	component: ProductsPage,
});

// ── Portfolio ────────────────────────────────────────────────────────────
const PortfolioPage = lazy(() => import("@/features/portfolio/PortfolioPage"));
const portfolioRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/portfolio",
	validateSearch: z.object({
		id: z.string().optional(),
		demo: z.string().optional(),
		// a derivative's terms from the workbench, encoded like `?p=` (WP 28)
		trade: z.string().optional(),
	}).parse,
	component: PortfolioPage,
});

// ── Market making: the paper market maker (issue 1051) ─────────────────
const MarketMakingPage = lazy(
	() => import("@/features/market-making/MarketMakingPage"),
);
const marketMakingRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/market-making",
	validateSearch: z.object({
		day: z.string().date().optional().catch(undefined),
	}).parse,
	component: MarketMakingPage,
});

// ── Backtest ─────────────────────────────────────────────────────────────
// The configuration is one base64 parameter: a backtest is a link.
const BacktestPage = lazy(() => import("@/features/backtest/BacktestPage"));
const backtestRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/backtest",
	validateSearch: z.object({
		c: z.string().optional(),
		tab: z.string().optional(),
		view: z.string().optional(),
	}).parse,
	component: BacktestPage,
});

// ── About ────────────────────────────────────────────────────────────────
const AboutPage = lazy(() => import("@/features/about/AboutPage"));
const aboutRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/about",
	component: AboutPage,
});

// ── Infrastructure (issue 404): the system behind the site ──────────────
const InfrastructurePage = lazy(
	() => import("@/features/infrastructure/InfrastructurePage"),
);
const infrastructureRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/infrastructure",
	component: InfrastructurePage,
});

// ── Legal pages (from the footer, not in the nav) ────────────────────────
const LegalNoticePage = lazy(() => import("@/features/legal/LegalNoticePage"));
const PrivacyPage = lazy(() => import("@/features/legal/PrivacyPage"));
const TermsPage = lazy(() => import("@/features/legal/TermsPage"));
const SecurityPage = lazy(() => import("@/features/legal/SecurityPage"));
const legalRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/legal",
	component: LegalNoticePage,
});
const privacyRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/privacy",
	component: PrivacyPage,
});
const termsRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/terms",
	component: TermsPage,
});
const securityRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/security",
	component: SecurityPage,
});

// ── Profile (from the avatar menu, not in the nav) ───────────────────────
const ProfilePage = lazy(() => import("@/features/auth/ProfilePage"));
const profileRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/profile",
	component: ProfilePage,
});

// ── Admin panel (from the avatar menu, administrators only) ──────────────
const AdminPage = lazy(() => import("@/features/admin/AdminPage"));
const adminRoute = createRoute({
	getParentRoute: () => rootRoute,
	path: "/admin",
	component: AdminPage,
});

const routeTree = rootRoute.addChildren([
	indexRoute,
	visualizeRoute,
	marketRoute,
	ratesRoute,
	creditRoute,
	marketMakingRoute,
	xvaRoute,
	frtbRoute,
	priceRoute,
	simulationRoute,
	scriptingRoute,
	productsRoute,
	portfolioRoute,
	backtestRoute,
	aboutRoute,
	infrastructureRoute,
	legalRoute,
	privacyRoute,
	termsRoute,
	securityRoute,
	profileRoute,
	adminRoute,
]);

export const router = createRouter({
	routeTree,
	defaultPreload: "intent",
	defaultPreloadStaleTime: 0,
	scrollRestoration: true,
});

declare module "@tanstack/react-router" {
	interface Register {
		router: typeof router;
	}
}

/** The navigation's pages; an administrator may hide some (useNavPages). */
export const ROUTES = NAV_PAGES;

/** Browser-tab titles; a path missing here gets the bare site name. */
export const PAGE_TITLES: Record<string, string> = {
	...Object.fromEntries(ROUTES.map((r) => [r.path, r.label])),
	"/legal": "Legal notice",
	"/privacy": "Privacy policy",
	"/terms": "Terms & disclaimer",
	"/security": "Reporting a vulnerability",
	"/profile": "Profile",
	"/admin": "Admin",
};
