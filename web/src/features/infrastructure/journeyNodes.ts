import type { RepoKey } from "./topology";

/**
 * The components a pricing request goes through (issue 404), placed on the
 * journey diagram's viewBox (1000 x 520), with what each does.
 */

export type JourneyNode = {
	id: string;
	label: string;
	sub: string;
	repo: RepoKey;
	x: number;
	y: number;
	detail: string;
	/** a page of the site, or the code on GitHub */
	link?: { href: string; label: string };
};

const GH = "https://github.com/HadrienT/quant-modeling/tree/main/";

export const NODES: JourneyNode[] = [
	{
		id: "browser",
		label: "Browser",
		sub: "React + Vite",
		repo: "outside",
		x: 70,
		y: 70,
		detail:
			"The page builds the request from its inputs; the URL holds the whole state, so a pricing is a link.",
		link: { href: "/price", label: "Open the Pricing page" },
	},
	{
		id: "edge",
		label: "Cloudflare",
		sub: "TLS, WAF",
		repo: "outside",
		x: 230,
		y: 70,
		detail:
			"HTTPS ends at Cloudflare's edge, which forwards through the tunnel: the server exposes no port to the internet.",
	},
	{
		id: "tunnel",
		label: "cloudflared",
		sub: "outbound tunnel",
		repo: "qm",
		x: 390,
		y: 70,
		detail:
			"The tunnel connector runs on the server and dials out to Cloudflare.",
	},
	{
		id: "nginx",
		label: "nginx",
		sub: "static + proxy",
		repo: "qm",
		x: 550,
		y: 70,
		detail:
			"Serves the front-end build and proxies the API to uvicorn in the same container.",
	},
	{
		id: "api",
		label: "FastAPI",
		sub: "JWT, slots, cache",
		repo: "qm",
		x: 720,
		y: 70,
		detail:
			"Authenticates, takes a pricing slot (a 429 past the queue), and serves repeated requests from a cache.",
		link: { href: `${GH}api/app`, label: "api/app on GitHub" },
	},
	{
		id: "pg",
		label: "Market data",
		sub: "Postgres",
		repo: "ingest",
		x: 900,
		y: 200,
		detail:
			"The snapshot of the day: close, cleaned option chain with its forwards, curves, dividends. Never a live source: missing data is an explicit error.",
		link: { href: "/market", label: "Open the Market page" },
	},
	{
		id: "calib",
		label: "Calibration",
		sub: "eSSVI, Dupire, Heston",
		repo: "qm",
		x: 720,
		y: 200,
		detail:
			"An arbitrage-free eSSVI surface, the Dupire local vol, Heston, SLV leverage and rough Bergomi, each cached per snapshot.",
	},
	{
		id: "engine",
		label: "C++ engine",
		sub: "CPU or 2 × V100",
		repo: "qm",
		x: 550,
		y: 200,
		detail:
			"The payoff script compiled to a CUDA kernel at run time (kept on disk), adjoint greeks, multilevel RQMC; the CPU tape is the oracle.",
		link: { href: `${GH}include/quantModeling`, label: "The C++ library" },
	},
	{
		id: "kernels",
		label: "Kernel cache",
		sub: "NVRTC + nvJitLink",
		repo: "qm",
		x: 390,
		y: 200,
		detail:
			"Compiled kernels, keyed by their source and the library build, warmed before a deployment takes traffic.",
	},
	{
		id: "spool",
		label: "Spool",
		sub: "never blocks",
		repo: "qm",
		x: 720,
		y: 330,
		detail:
			"Each valuation's audit event waits here when the platform is away, and leaves on its own.",
	},
	{
		id: "kafka",
		label: "Kafka",
		sub: "schema registry",
		repo: "platform",
		x: 550,
		y: 330,
		detail: "The pricing.valuation events, versioned by a schema registry.",
	},
	{
		id: "sink",
		label: "Audit sink",
		sub: "idempotent",
		repo: "platform",
		x: 390,
		y: 330,
		detail: "Consumes the topic and writes each event once.",
	},
	{
		id: "audit",
		label: "Audit DB",
		sub: "append-only",
		repo: "platform",
		x: 230,
		y: 330,
		detail:
			"Postgres where rows are never updated nor deleted: price = f(instrument, market, model, code, seed).",
	},
	{
		id: "otel",
		label: "OTel Collector",
		sub: "OTLP",
		repo: "platform",
		x: 720,
		y: 450,
		detail:
			"Traces and metrics of every request, with the trace id in the logs.",
	},
	{
		id: "obs",
		label: "Observability",
		sub: "Tempo, Prometheus, Loki",
		repo: "platform",
		x: 470,
		y: 450,
		detail: "Never a ticker, a user or an IP as a label.",
	},
	{
		id: "grafana",
		label: "Grafana",
		sub: "dashboards, alerts",
		repo: "platform",
		x: 230,
		y: 450,
		detail: "Latency by product and model, GPU use, the audit pipeline's lag.",
	},
];
