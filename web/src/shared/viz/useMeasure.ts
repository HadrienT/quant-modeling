import { useLayoutEffect, useState } from "react";

/**
 * Track an element's content-box size for responsive SVG charts.
 *
 * Returns a callback ref, not a ref object: a chart that first renders its
 * empty or loading state mounts the measured element only later, and an
 * effect keyed on a ref object would never see it, leaving the chart at its
 * fallback width for good.
 *
 * `measured` turns true once the observer has reported a size. A chart
 * falls back to a default width until then (jsdom has no layout), but a
 * measured width of zero means the element is hidden (a closed `<details>`,
 * an inactive tab): the chart then draws nothing rather than a full-width
 * svg of ticks into a zero-size box (issue 723).
 */
export function useMeasure<T extends HTMLElement>() {
	const [el, setEl] = useState<T | null>(null);
	const [size, setSize] = useState({ width: 0, height: 0, measured: false });

	useLayoutEffect(() => {
		if (!el) return;
		const ro = new ResizeObserver(([entry]) => {
			if (!entry) return;
			const { width, height } = entry.contentRect;
			setSize((prev) =>
				prev.measured && prev.width === width && prev.height === height
					? prev
					: { width, height, measured: true },
			);
		});
		ro.observe(el);
		return () => ro.disconnect();
	}, [el]);

	return [setEl, size] as const;
}
