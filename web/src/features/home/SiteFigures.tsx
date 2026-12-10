import { useCodeStats, useInfrastructure } from "@/shared/api";

const INT = new Intl.NumberFormat("en");
const COMPACT = new Intl.NumberFormat("en", {
	notation: "compact",
	maximumFractionDigits: 1,
});

/**
 * The code and data behind the site, in one strip. Every figure is counted,
 * never typed: the tests by scripts/code_stats.py when the image is built,
 * the data and the GPUs by the API (issue 404, the Infrastructure page's
 * sources). A figure with no source shows "—".
 */
export function SiteFigures() {
	const code = useCodeStats().data;
	const infra = useInfrastructure().data;
	const ds = infra?.datasets ?? [];
	const rows = ds.some((d) => d.rows_estimate != null)
		? ds.reduce((s, d) => s + (d.rows_estimate ?? 0), 0)
		: null;
	const gpu = infra?.gpu_name?.match(/V100|A100|H100|[A-Z]\d{2,4}/)?.[0];
	const figures: [string, string][] = [
		[
			"C++ test cases",
			code?.tests.cpp_cases ? INT.format(code.tests.cpp_cases) : "—",
		],
		["API tests", code?.tests.pytest ? INT.format(code.tests.pytest) : "—"],
		["Market datasets", infra ? String(ds.length) : "—"],
		["Rows of market data", rows == null ? "—" : `≈ ${COMPACT.format(rows)}`],
		[
			"GPU Monte Carlo",
			infra?.gpus
				? `${infra.gpus} × ${gpu ?? "GPU"}`
				: infra
					? "CPU only"
					: "—",
		],
	];
	return (
		<section aria-label="The site in figures">
			<dl className="grid grid-cols-2 gap-px border border-hairline bg-hairline font-mono sm:grid-cols-3 lg:grid-cols-5">
				{figures.map(([label, value]) => (
					<div
						key={label}
						className="flex flex-col-reverse gap-1 bg-surface px-4 py-4 last:col-span-2 sm:last:col-span-1"
					>
						<dt className="text-2xs tracking-wide text-ink-muted uppercase">
							{label}
						</dt>
						<dd className="text-2xl text-ink tabular-nums">{value}</dd>
					</div>
				))}
			</dl>
		</section>
	);
}
