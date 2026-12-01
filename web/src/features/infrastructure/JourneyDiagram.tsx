import { useEffect, useState } from "react";
import { Pause, Play, SkipBack, SkipForward } from "lucide-react";
import { Button, cn } from "@/shared/ui";
import { NODE_BY_ID, STEPS, edgePath } from "./journey";
import { type JourneyNode, NODES } from "./journeyNodes";
import { Node } from "./JourneyParts";
import { useReducedMotion } from "./useReducedMotion";
import { NodePanel } from "./NodePanel";

const STEP_MS = 3200;

const LANE_COLOR = {
	request: "var(--color-accent)",
	audit: "var(--color-series-2)",
	telemetry: "var(--color-series-4)",
} as const;

/**
 * A pricing request's journey (issue 404): every hop lit in turn, packets
 * running along the lit edges, a caption per step; click a component for
 * what it does. Below md, the same steps as a vertical list.
 */
export function JourneyDiagram() {
	const reduced = useReducedMotion();
	const [step, setStep] = useState(0);
	const [playing, setPlaying] = useState(!reduced);
	const [selected, setSelected] = useState<JourneyNode | null>(null);
	useEffect(() => {
		if (!playing) return;
		const t = setTimeout(() => setStep((s) => (s + 1) % STEPS.length), STEP_MS);
		return () => clearTimeout(t);
	}, [playing, step]);

	const current = STEPS[step]!;
	const lit = new Set(current.edges.flat());
	const color = LANE_COLOR[current.lane];
	const allEdges = STEPS.flatMap((s) => s.edges);

	return (
		<div className="flex flex-col gap-3">
			<div className="hidden overflow-hidden rounded-lg border border-hairline bg-surface md:block">
				<svg
					viewBox="0 0 1000 520"
					className="h-auto w-full"
					role="img"
					aria-label="A pricing request's journey through the system"
				>
					<defs>
						<filter id="qm-glow" x="-50%" y="-50%" width="200%" height="200%">
							<feGaussianBlur stdDeviation="3" />
						</filter>
					</defs>
					{allEdges.map(([a, b], i) => (
						<path
							key={i}
							d={edgePath(NODE_BY_ID.get(a)!, NODE_BY_ID.get(b)!)}
							fill="none"
							stroke="var(--color-hairline)"
							strokeWidth={1.5}
							strokeDasharray={a === "audit" ? "4 4" : undefined}
						/>
					))}
					{current.edges.map(([a, b], i) => {
						const d = edgePath(NODE_BY_ID.get(a)!, NODE_BY_ID.get(b)!);
						return (
							<g key={`${step}-${i}`}>
								<path d={d} fill="none" stroke={color} strokeWidth={2.5} />
								{!reduced &&
									[0, 0.45, 0.9].map((delay) => (
										<circle
											key={delay}
											r={5}
											fill={color}
											filter="url(#qm-glow)"
										>
											<animateMotion
												dur="1.4s"
												begin={`${delay + i * 0.35}s`}
												repeatCount="indefinite"
												path={d}
											/>
										</circle>
									))}
							</g>
						);
					})}
					{NODES.map((n) => (
						<Node
							key={n.id}
							n={n}
							lit={lit.has(n.id)}
							selected={selected?.id === n.id}
							onSelect={() => setSelected(n)}
						/>
					))}
					<text x={20} y={505} fontSize={11} fill="var(--color-ink-muted)">
						Request · audit · telemetry lanes — click a component
					</text>
				</svg>
			</div>
			<div className="flex flex-wrap items-center gap-2">
				<Button
					size="sm"
					variant="ghost"
					aria-label="Previous step"
					onClick={() => setStep((step + STEPS.length - 1) % STEPS.length)}
				>
					<SkipBack className="size-3.5" />
				</Button>
				<Button
					size="sm"
					variant="ghost"
					aria-label={playing ? "Pause" : "Play"}
					onClick={() => setPlaying(!playing)}
				>
					{playing ? (
						<Pause className="size-3.5" />
					) : (
						<Play className="size-3.5" />
					)}
				</Button>
				<Button
					size="sm"
					variant="ghost"
					aria-label="Next step"
					onClick={() => setStep((step + 1) % STEPS.length)}
				>
					<SkipForward className="size-3.5" />
				</Button>
				<span className="font-mono text-2xs text-ink-muted">
					{step + 1} / {STEPS.length}
				</span>
				<p
					role="status"
					aria-live="polite"
					className="min-w-0 flex-1 text-sm text-ink"
					style={{ borderLeft: `3px solid ${color}`, paddingLeft: 8 }}
				>
					{current.caption}
				</p>
			</div>
			<ol className="flex flex-col gap-2 md:hidden">
				{STEPS.map((s, i) => (
					<li
						key={i}
						className={cn(
							"rounded-md border border-hairline p-3 text-sm",
							i === step ? "text-ink" : "text-ink-secondary",
						)}
						style={{ borderLeft: `3px solid ${LANE_COLOR[s.lane]}` }}
					>
						<span className="font-mono text-2xs text-ink-muted">{i + 1}. </span>
						{s.caption}
					</li>
				))}
			</ol>
			{selected && (
				<NodePanel node={selected} onClose={() => setSelected(null)} />
			)}
		</div>
	);
}
