import { fireEvent, render, screen, within } from "@testing-library/react";
import { beforeEach, describe, expect, it, vi } from "vitest";
import { nearestIndex } from "../format";
import { GrowthChart } from "./GrowthChart";

const dates = ["2026-03-02", "2026-03-03", "2026-03-04", "2026-03-05"];

beforeEach(() => {
	// jsdom has no layout: the plot is 300 px wide, a day every 100 px.
	vi.spyOn(Element.prototype, "getBoundingClientRect").mockReturnValue(
		new DOMRect(0, 0, 300, 200),
	);
});

const move = (clientX: number) =>
	fireEvent(
		screen.getByTestId("cursor-area"),
		new MouseEvent("pointermove", { bubbles: true, clientX }),
	);
const readout = () => within(screen.getByTestId("cursor-readout"));

describe("GrowthChart's cursor", () => {
	it("reads every series at the date under the pointer", () => {
		render(
			<GrowthChart
				dates={dates}
				series={[
					{ label: "Strategy", values: [1e6, 1_010_000, 1_234_567, 1_020_000] },
					{ label: "Benchmark", values: [1e6, null, 999_000, 998_000] },
				]}
			/>,
		);
		expect(screen.queryByTestId("cursor-readout")).toBeNull();

		move(190);
		expect(readout().getByText("2026-03-04")).toBeInTheDocument();
		expect(readout().getByText("1,234,567")).toBeInTheDocument();
		expect(readout().getByText("999,000")).toBeInTheDocument();

		// A hole is a dash, not a value of a neighbouring day.
		move(110);
		expect(readout().getByText("2026-03-03")).toBeInTheDocument();
		expect(readout().getByText("—")).toBeInTheDocument();

		fireEvent.pointerOut(screen.getByTestId("cursor-area"));
		expect(screen.queryByTestId("cursor-readout")).toBeNull();
	});
});

describe("nearestIndex", () => {
	it("finds the nearest point, past the ends too", () => {
		const x = [0, 1, 3, 7];
		expect(
			[-5, 0.4, 0.6, 1.9, 2.1, 6, 50].map((v) => nearestIndex(x, v)),
		).toEqual([0, 0, 1, 1, 2, 3, 3]);
		expect(nearestIndex([4], 9)).toBe(0);
	});
});
