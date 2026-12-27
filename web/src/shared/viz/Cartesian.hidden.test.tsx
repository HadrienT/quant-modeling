import { act, render, screen } from "@testing-library/react";
import { afterEach, describe, expect, it } from "vitest";
import { Cartesian } from "./Cartesian";

/**
 * A chart in a hidden box (a closed <details>, an inactive tab) is measured
 * at zero width: it draws nothing rather than its fallback-width svg of
 * ticks (issue 723). Before any measurement (jsdom has no layout) it keeps
 * drawing at the fallback width.
 */
const original = window.ResizeObserver;
let report: ((width: number) => void) | null = null;

class FakeResizeObserver {
	constructor(private cb: ResizeObserverCallback) {}
	observe(el: Element) {
		report = (width) =>
			this.cb(
				[{ target: el, contentRect: { width, height: 0 } } as never],
				this as never,
			);
	}
	unobserve() {}
	disconnect() {}
}

function chart() {
	return render(
		<Cartesian xDomain={[0, 1]} yDomain={[0, 1]}>
			{() => null}
		</Cartesian>,
	);
}

describe("Cartesian in a hidden box", () => {
	afterEach(() => {
		window.ResizeObserver = original;
		report = null;
	});

	it("draws at the fallback width before any measurement", () => {
		chart();
		expect(screen.getByRole("img")).toHaveAttribute("width", "640");
	});

	it("draws nothing while measured at zero width, then draws when shown", () => {
		window.ResizeObserver = FakeResizeObserver as never;
		chart();
		act(() => report!(0));
		expect(screen.queryByRole("img")).toBeNull();
		act(() => report!(480));
		expect(screen.getByRole("img")).toHaveAttribute("width", "480");
	});
});
