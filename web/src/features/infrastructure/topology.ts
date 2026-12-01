/**
 * The system behind the site, described as data (issue 404): the machine,
 * the containers of each repository, and a pricing request's journey as
 * nodes, edges and captions. The renderers only draw what is here. Nothing
 * secret: no hostname, port or credential.
 */

export type RepoKey = "qm" | "ingest" | "platform" | "backtest" | "outside";

export const REPOS: Record<
	RepoKey,
	{ name: string; color: string; role: string; url?: string }
> = {
	qm: {
		name: "quant-modeling",
		color: "var(--color-series-1)",
		role: "C++ pricing library, Python bindings, API, this front end",
		url: "https://github.com/HadrienT/quant-modeling",
	},
	ingest: {
		name: "data-ingest",
		color: "var(--color-series-3)",
		role: "Every market dataset: Airflow DAGs into Postgres",
	},
	platform: {
		name: "quant-platform",
		color: "var(--color-series-2)",
		role: "Audit trail, logs, metrics and traces",
		url: "https://github.com/HadrienT/quant-platform",
	},
	backtest: {
		name: "quant-backtest",
		color: "var(--color-series-7)",
		role: "Backtest engine in C++, linked into the API as a wheel",
		url: "https://github.com/HadrienT/quant-backtest",
	},
	outside: {
		name: "outside the server",
		color: "var(--color-ink-muted)",
		role: "The visitor's browser and Cloudflare's edge",
	},
};

export const MACHINE = {
	title: "One self-hosted server",
	specs: [
		{
			label: "CPU",
			value: "2 × Xeon E5-2680 v4",
			detail: "28 cores, 56 threads, AVX2 + FMA",
		},
		{ label: "Memory", value: "~47 GB", detail: "shared by every container" },
		{
			label: "GPU",
			value: "2 × Tesla V100",
			detail: "16 GB each, FP64 Monte-Carlo",
		},
		{
			label: "Network",
			value: "Cloudflare tunnel",
			detail: "outbound only: no open port",
		},
	],
};

export const CONTAINERS: { repo: RepoKey; names: string[] }[] = [
	{
		repo: "qm",
		names: ["app (nginx + uvicorn + C++ via pybind11, CUDA)", "cloudflared"],
	},
	{
		repo: "ingest",
		names: [
			"postgres",
			"ingest",
			"capture",
			"airflow-apiserver",
			"airflow-scheduler",
			"airflow-postgres",
		],
	},
	{
		repo: "platform",
		names: [
			"kafka",
			"schema-registry",
			"akhq",
			"audit-sink",
			"qm-audit (append-only Postgres)",
			"data-quality",
			"otel-collector",
			"prometheus",
			"loki",
			"tempo",
			"kafka-exporter",
			"grafana",
		],
	},
	{ repo: "backtest", names: ["quantbacktest wheel, inside app"] },
];
