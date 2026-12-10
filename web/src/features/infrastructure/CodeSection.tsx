import { SectionLabel } from "@/shared/ui";
import { type CodeStats, useCodeStats } from "@/shared/api";
import { REPOS, type RepoKey } from "./topology";

const INT = new Intl.NumberFormat("en");
const KEY: Record<string, RepoKey> = {
	"quant-modeling": "qm",
	"data-ingest": "ingest",
	"quant-platform": "platform",
	"quant-backtest": "backtest",
};
const SHADES = [1, 0.78, 0.6, 0.45, 0.33, 0.25];
const TESTS: [string, string][] = [
	["cpp_cases", "C++ test cases (GoogleTest)"],
	["pytest", "API tests (pytest)"],
	["vitest", "Front-end tests (vitest)"],
	["ci_jobs", "CI jobs per push"],
];

/**
 * The code itself (issue 404): lines of each layer of each repository, the
 * C++ split, the tests. Counted by scripts/code_stats.py when the image is
 * built (non-blank lines), never typed.
 */
export function CodeSection() {
	const q = useCodeStats();
	if (!q.data)
		return (
			<p className="text-sm text-ink-muted">
				{q.isLoading
					? "…"
					: "— (the figures are counted when the site is deployed; this build has none)"}
			</p>
		);
	const { repos, cpp_split, tests, generated } = q.data;
	const total = (r: CodeStats["repos"][number]) =>
		r.layers.reduce((s, l) => s + l.lines, 0);
	const max = Math.max(...repos.map(total));
	const cpp = cpp_split.reduce((s, x) => s + x.lines, 0);
	return (
		<div className="flex flex-col gap-5">
			<div className="flex flex-col gap-3">
				{repos.map((r) => {
					const color = REPOS[KEY[r.name] ?? "outside"].color;
					return (
						<div key={r.name} className="flex flex-col gap-1">
							<div className="flex items-baseline justify-between text-2xs">
								<span className="font-semibold" style={{ color }}>
									{r.name}
								</span>
								<span className="font-mono text-ink-muted">
									{INT.format(total(r))} lines
								</span>
							</div>
							<div
								className="flex h-6 overflow-hidden rounded-sm"
								style={{ width: `${(100 * total(r)) / max}%` }}
							>
								{r.layers.map((l, i) => (
									<div
										key={l.name}
										title={`${l.name}: ${INT.format(l.lines)} lines in ${l.files} files`}
										className="h-full border-r border-canvas"
										style={{
											flex: l.lines,
											background: color,
											opacity: SHADES[i % SHADES.length],
										}}
									/>
								))}
							</div>
							<div className="flex flex-wrap gap-x-3 text-2xs text-ink-muted">
								{r.layers.map((l) => (
									<span key={l.name}>
										{l.name} {INT.format(l.lines)}
									</span>
								))}
							</div>
						</div>
					);
				})}
			</div>
			<div className="flex flex-col gap-1">
				<SectionLabel>
					The C++ split: what a desk library keeps apart
				</SectionLabel>
				<div className="flex h-12 overflow-hidden rounded-md">
					{cpp_split.map((x, i) => (
						<div
							key={x.name}
							className="flex min-w-0 flex-col justify-center border-r border-canvas px-2 text-2xs"
							style={{
								flex: x.lines,
								background: `var(--color-series-${i + 1})`,
								color: "var(--color-accent-ink)",
							}}
							title={`${x.name} (${x.role}): ${INT.format(x.lines)} lines, ${((100 * x.lines) / cpp).toFixed(0)} %`}
						>
							<span className="truncate font-semibold">{x.role}</span>
							<span className="truncate font-mono opacity-90">{x.name}</span>
						</div>
					))}
				</div>
			</div>
			<div className="grid grid-cols-2 gap-3 md:grid-cols-4">
				{TESTS.map(([k, label]) => (
					<div
						key={k}
						className="rounded-lg border border-hairline bg-surface p-3"
					>
						<div className="font-mono text-xl font-semibold text-ink">
							{tests[k] == null ? "—" : INT.format(tests[k]!)}
						</div>
						<div className="text-2xs text-ink-secondary">{label}</div>
					</div>
				))}
			</div>
			<p className="text-2xs text-ink-muted">
				Counted at build time, {generated.slice(0, 10)}: non-blank lines.
			</p>
		</div>
	);
}
