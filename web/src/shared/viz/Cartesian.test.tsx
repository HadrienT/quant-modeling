import { render, screen, within } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import { textAnchor } from "@/shared/test/svg";
import { Cartesian } from "./Cartesian";

const HEIGHT = 280;

function chart(props: {
	xLabel?: string;
	yLabel?: string;
	yDomain?: [number, number];
	yFormat?: (v: number) => string;
	margin: { top: number; right: number; bottom: number; left: number };
}) {
	render(
		<Cartesian
			height={HEIGHT}
			xDomain={[0.7, 1.3]}
			yDomain={props.yDomain ?? [0.1, 0.3]}
			{...props}
		>
			{() => null}
		</Cartesian>,
	);
}

describe("Cartesian", () => {
	// issue 711: visx sets the title's baseline 36 px under the axis by default,
	// past the 34 px bottom margin of the smile chart: "K / F" was clipped.
	it.each([28, 34, 44])(
		"keeps the x-axis title inside the svg with a %i px bottom margin",
		(bottom) => {
			chart({
				xLabel: "K / F",
				margin: { top: 12, right: 28, bottom, left: 52 },
			});
			const { y } = textAnchor(
				within(screen.getByRole("img")).getByText("K / F"),
			);
			expect(y + 3).toBeLessThanOrEqual(HEIGHT); // a 10 px face's descenders
		},
	);

	// issue 717: the rotated y title's baseline sat 44 px left of the axis
	// (visx's 36 px offset plus the tick), so a 44 px left margin cut its
	// ascenders, and tick labels wider than 26 px ran under it.
	it.each([
		["short ticks, default margin", [0.1, 0.3], undefined, 44],
		["short ticks, narrow margin", [0.1, 0.3], undefined, 20],
		["wide ticks", [0, 2e6], (v: number) => v.toLocaleString("en-US"), 56],
	] as const)(
		"keeps the y-axis title inside the svg and clear of the ticks: %s",
		(_, yDomain, yFormat, left) => {
			chart({
				yLabel: "USD",
				yDomain: [...yDomain],
				yFormat,
				margin: { top: 12, right: 16, bottom: 28, left },
			});
			// Within the chart: visx measures strings in a hidden svg of its own.
			const svg = within(screen.getByRole("img"));
			const title = textAnchor(svg.getByText("USD"));
			expect(title.rotation).toBe(-90);
			// Rotated -90°, the glyphs' ascenders reach left of the baseline:
			// at most 0.905 em in Arial, 9.05 px at 10 px.
			expect(title.x - 9.05).toBeGreaterThanOrEqual(0);
			// Its descenders (0.212 em) stay right of the widest tick label's
			// left edge, a mono label of 0.6 em a glyph ending at its anchor (visx's
			// Text drops the dx it is given).
			const ticks = svg
				.getAllByText(/\d/)
				.map((t) => ({ at: textAnchor(t), n: t.textContent!.length }))
				.filter(({ at }) => at.rotation === 0 && at.y < HEIGHT - 28);
			expect(ticks.length).toBeGreaterThan(2);
			const leftmost = Math.min(...ticks.map(({ at, n }) => at.x - n * 6));
			expect(title.x + 2.12).toBeLessThanOrEqual(leftmost);
			expect(title.y).toBeGreaterThan(0);
			expect(title.y).toBeLessThan(HEIGHT);
		},
	);
});
