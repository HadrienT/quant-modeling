import { render } from "@testing-library/react";
import { describe, expect, it } from "vitest";
import { Cartesian } from "./Cartesian";

/** The x-axis title's bottom edge, in the svg's coordinates: its group's
 * vertical offset plus the text's baseline, plus the descenders' room. */
function titleBottom(svg: SVGSVGElement, label: string): number {
	const text = [...svg.querySelectorAll("text")].find(
		(t) => t.textContent === label,
	)!;
	let y = Number(text.getAttribute("y") ?? 0);
	for (let el: Element | null = text.parentElement; el && el !== svg;) {
		const m = /translate\(\s*[-\d.]+[ ,]+([-\d.]+)\s*\)/.exec(
			el.getAttribute("transform") ?? "",
		);
		if (m) y += Number(m[1]);
		el = el.parentElement;
	}
	return y + 3; // a 10 px mono face's descenders
}

describe("Cartesian", () => {
	// issue 711: visx sets the title's baseline 36 px under the axis by default,
	// past the 34 px bottom margin of the smile chart: "K / F" was clipped.
	it.each([28, 34, 44])(
		"keeps the x-axis title inside the svg with a %i px bottom margin",
		(bottom) => {
			const { container } = render(
				<Cartesian
					height={280}
					xDomain={[0.7, 1.3]}
					yDomain={[0.1, 0.3]}
					xLabel="K / F"
					margin={{ top: 12, right: 28, bottom, left: 52 }}
				>
					{() => null}
				</Cartesian>,
			);
			const svg = container.querySelector("svg")!;
			expect(titleBottom(svg, "K / F")).toBeLessThanOrEqual(280);
		},
	);
});
