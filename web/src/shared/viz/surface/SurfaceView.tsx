import { Suspense, lazy, useMemo, useState } from "react";
import { Box, Camera, Grid3x3, Table2 } from "lucide-react";
import { Button, Segmented } from "@/shared/ui";
import { ChartSkeleton } from "@/shared/ui/states";
import { SurfaceHeatmap } from "../charts/SurfaceHeatmap";
import {
	type SurfaceGrid,
	holeFraction,
	robustZExtent,
	zAt,
} from "./SurfaceGrid";
import type { PresetView } from "./SurfaceScene";

const SurfaceScene = lazy(() =>
	import("./SurfaceScene").then((m) => ({ default: m.SurfaceScene })),
);

/**
 * WebGL surface with mandatory graceful degradation (blueprint WP 05 §7):
 *  - no WebGL2 / lost context → the 2D heatmap, with a reason
 *  - prefers-reduced-motion → no camera transitions or auto-rotate
 *  - screen reader / keyboard only → the table view (always reachable, not
 *    hidden behind a preference)
 */
export function SurfaceView({
	grid,
	mode = "sequential",
	title,
	height = 420,
	viewLabels = { front: "Smile", profile: "Term" },
}: {
	grid?: SurfaceGrid;
	mode?: "sequential" | "divergent";
	title?: string;
	height?: number;
	/** What the front view (along x) and the side view (along y) show: a
	 * smile and a term structure on a volatility surface, other things on
	 * other surfaces. */
	viewLabels?: { front: string; profile: string };
}) {
	const webgl = useMemo(hasWebGL2, []);
	const reducedMotion = useMemo(
		() =>
			typeof window !== "undefined" &&
			window.matchMedia?.("(prefers-reduced-motion: reduce)").matches,
		[],
	);

	const [view, setView] = useState<PresetView>("three-quarter");
	const [showGrid, setShowGrid] = useState(false);
	const [showTable, setShowTable] = useState(false);

	if (!grid) return <ChartSkeleton className="!aspect-auto" />;

	// How many non-hole cells fall outside the percentile-clipped display
	// range (see robustZExtent) -- surfaced here rather than silently
	// clipped, same rationale as the hole-fraction note: a viewer should be
	// able to tell that a handful of near-zero-DTE wing values are being
	// capped for legibility, not hidden.
	const [clipLo, clipHi] = robustZExtent(grid);
	let clippedCells = 0;
	for (let i = 0; i < grid.z.length; i++) {
		const v = grid.z[i]!;
		if (!Number.isNaN(v) && (v < clipLo || v > clipHi)) clippedCells++;
	}

	const heatmapGrid = {
		x: Array.from(grid.x),
		y: Array.from(grid.y),
		z: Array.from(grid.y, (_, yi) =>
			Array.from(grid.x, (_, xi) => {
				const v = zAt(grid, xi, yi);
				return Number.isNaN(v) ? null : v;
			}),
		),
		xLabel: grid.axes.x.label,
		yLabel: grid.axes.y.label,
	};

	if (!webgl) {
		return (
			<div className="flex flex-col gap-2">
				<p className="text-2xs text-warning">
					WebGL2 is unavailable — showing the 2D heatmap instead.
				</p>
				<SurfaceHeatmap grid={heatmapGrid} title={title} />
			</div>
		);
	}

	return (
		<figure className="flex flex-col gap-2 rounded-sm border border-hairline bg-surface p-3">
			<div className="flex flex-wrap items-center justify-between gap-2">
				<figcaption className="text-sm font-medium text-ink">
					{title}
					{(holeFraction(grid) > 0 || clippedCells > 0) && (
						<span className="ml-2 text-2xs text-ink-muted">
							{[
								holeFraction(grid) > 0 &&
									`${(holeFraction(grid) * 100).toFixed(0)}% holes shown as absence`,
								clippedCells > 0 &&
									`${clippedCells} outlier${clippedCells === 1 ? "" : "s"} clipped to the display range`,
							]
								.filter(Boolean)
								.join(" · ")}
						</span>
					)}
				</figcaption>
				{/* Views and icons need 420 px: on a phone the row scrolls rather
				    than widening the page (issue 720). The views are one
				    exclusive group, the shared Segmented (40 px segments on a
				    phone, issue 723); the icons are independent switches. */}
				<div className="flex max-w-full min-w-0 items-center gap-1 overflow-x-auto max-sm:gap-2">
					<div className="shrink-0">
						<Segmented
							label="Camera view"
							options={[
								{ value: "three-quarter" as PresetView, label: "3/4" },
								{ value: "front" as PresetView, label: viewLabels.front },
								{ value: "profile" as PresetView, label: viewLabels.profile },
								{ value: "top" as PresetView, label: "Top" },
							]}
							value={view}
							onChange={setView}
						/>
					</div>
					<Button
						size="icon"
						variant="ghost"
						aria-pressed={showGrid}
						aria-label="Toggle data grid overlay"
						onClick={() => setShowGrid((v) => !v)}
					>
						<Grid3x3 className="size-3.5" />
					</Button>
					<Button
						size="icon"
						variant="ghost"
						aria-pressed={showTable}
						aria-label="Toggle table view"
						onClick={() => setShowTable((v) => !v)}
					>
						<Table2 className="size-3.5" />
					</Button>
					<Button
						size="icon"
						variant="ghost"
						aria-label="Export PNG"
						onClick={() => {
							import("./SurfaceScene").then((m) => {
								const url = m.exportSceneToPng();
								if (!url) return;
								const a = document.createElement("a");
								a.href = url;
								a.download = `${title ?? "surface"}.png`;
								a.click();
							});
						}}
					>
						<Camera className="size-3.5" />
					</Button>
				</div>
			</div>

			{showTable ? (
				<SurfaceHeatmap grid={heatmapGrid} />
			) : (
				<div style={{ height }}>
					<Suspense
						fallback={
							<div className="flex h-full items-center justify-center text-xs text-ink-muted">
								<Box className="mr-2 size-4 animate-pulse" />
								loading 3D engine…
							</div>
						}
					>
						<SurfaceScene
							grid={grid}
							mode={mode}
							view={view}
							showDataGrid={showGrid}
							reducedMotion={reducedMotion}
						/>
					</Suspense>
				</div>
			)}
		</figure>
	);
}

function hasWebGL2(): boolean {
	if (typeof document === "undefined") return false;
	// A browser without the WebGL2 API has no constructor for its context:
	// answer without creating a canvas (jsdom is one, and its getContext
	// reports "not implemented" on every call, issue 735).
	if (typeof WebGL2RenderingContext === "undefined") return false;
	try {
		const canvas = document.createElement("canvas");
		return !!canvas.getContext("webgl2");
	} catch {
		return false;
	}
}
