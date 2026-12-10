import { Cpu, HardDrive, Network, Zap } from "lucide-react";
import { CONTAINERS, MACHINE, REPOS } from "./topology";

const ICONS = [Cpu, HardDrive, Zap, Network];

/**
 * The machine (issue 404): one server, its hardware, and the containers each
 * repository runs on it, joined by the shared `dataplatform` network. The
 * GPU count is the API's own (live), not typed.
 */
export function MachineSection({
	gpus,
	gpuName,
}: {
	gpus: number | null | undefined;
	gpuName: string | null | undefined;
}) {
	return (
		<div className="relative overflow-hidden rounded-xl border border-hairline bg-surface p-5">
			<div
				aria-hidden
				className="pointer-events-none absolute inset-0 opacity-[0.07]"
				style={{
					backgroundImage:
						"repeating-linear-gradient(0deg, var(--color-ink) 0 1px, transparent 1px 22px)",
				}}
			/>
			<div className="relative flex flex-col gap-5">
				<div className="flex flex-wrap items-baseline gap-3">
					<span className="text-base font-semibold text-ink">
						{MACHINE.title}
					</span>
					<span className="flex items-center gap-1.5 text-2xs text-ink-muted">
						<span
							className="inline-block size-2 animate-pulse rounded-full"
							style={{
								background: gpus
									? "var(--color-good)"
									: "var(--color-ink-muted)",
							}}
						/>
						{gpus
							? `${gpus} × ${gpuName ?? "GPU"} serving the API now`
							: "GPU status: —"}
					</span>
				</div>
				<div className="grid grid-cols-2 gap-3 lg:grid-cols-4">
					{MACHINE.specs.map((s, i) => {
						const Icon = ICONS[i]!;
						return (
							<div
								key={s.label}
								className="flex flex-col gap-1 rounded-lg border border-hairline bg-surface-raised p-3"
							>
								<span className="flex items-center gap-1.5 font-mono text-2xs tracking-wide text-ink-muted uppercase">
									<Icon className="size-3.5" />
									{s.label}
								</span>
								<span className="text-sm font-semibold text-ink">
									{s.value}
								</span>
								<span className="text-2xs text-ink-secondary">{s.detail}</span>
							</div>
						);
					})}
				</div>
				<div className="grid gap-3 md:grid-cols-2 xl:grid-cols-4">
					{CONTAINERS.map(({ repo, names }) => {
						const r = REPOS[repo];
						return (
							<div
								key={repo}
								className="flex flex-col gap-2 rounded-lg border bg-surface-raised p-3"
								style={{ borderColor: r.color }}
							>
								<div className="flex flex-col">
									{r.url ? (
										<a
											href={r.url}
											target="_blank"
											rel="noreferrer"
											className="text-sm font-semibold hover:underline"
											style={{ color: r.color }}
										>
											{r.name}
										</a>
									) : (
										<span
											className="text-sm font-semibold"
											style={{ color: r.color }}
										>
											{r.name}
										</span>
									)}
									<span className="text-2xs text-ink-muted">{r.role}</span>
								</div>
								<ul className="flex flex-wrap gap-1">
									{names.map((n) => (
										<li
											key={n}
											className="rounded-sm border border-hairline bg-surface px-1.5 py-0.5 font-mono text-2xs text-ink-secondary"
										>
											{n}
										</li>
									))}
								</ul>
							</div>
						);
					})}
				</div>
				<div className="flex items-center gap-2 text-2xs text-ink-muted">
					<span className="h-px flex-1 bg-[repeating-linear-gradient(90deg,var(--color-accent)_0_6px,transparent_6px_10px)]" />
					<span className="font-mono">dataplatform</span>
					<span>— the Docker network every repository's containers share</span>
					<span className="h-px flex-1 bg-[repeating-linear-gradient(90deg,var(--color-accent)_0_6px,transparent_6px_10px)]" />
				</div>
			</div>
		</div>
	);
}
