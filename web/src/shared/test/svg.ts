/**
 * Where an svg <text> sits in its svg's coordinates, for chart layout tests
 * (jsdom draws nothing, so getBBox is not available): the anchor point
 * (its x, y attributes) carried through its own and its ancestors'
 * translate and rotate transforms, the total rotation in degrees, and its
 * text-anchor ("start" when unset, as in svg).
 */
export function textAnchor(text: Element): {
	x: number;
	y: number;
	rotation: number;
	anchor: string;
} {
	const span = text.tagName.toLowerCase() === "tspan";
	const owner = span && text.parentElement ? text.parentElement : text;
	const coord = (a: string) =>
		Number(text.getAttribute(a) ?? owner.getAttribute(a) ?? 0);
	let x = coord("x");
	let y = coord("y");
	let rotation = 0;
	// Up to the outermost svg: visx's Text nests its own, at its x and y.
	for (let el: Element | null = owner; el; el = el.parentElement) {
		if (el.tagName.toLowerCase() === "svg") {
			if (!el.parentElement?.closest("svg")) break;
			x += Number(el.getAttribute("x") ?? 0);
			y += Number(el.getAttribute("y") ?? 0);
			continue;
		}
		const ops = [
			...(el.getAttribute("transform") ?? "").matchAll(
				/(translate|rotate)\(([^)]*)\)/g,
			),
		];
		// The rightmost operation applies first.
		for (const [, op, args] of ops.reverse()) {
			const [a = 0, b = 0] = args!
				.split(/[\s,]+/)
				.filter(Boolean)
				.map(Number);
			if (op === "translate") {
				x += a;
				y += b;
			} else {
				const r = (a * Math.PI) / 180;
				[x, y] = [
					x * Math.cos(r) - y * Math.sin(r),
					x * Math.sin(r) + y * Math.cos(r),
				];
				rotation += a;
			}
		}
	}
	const anchor = owner.getAttribute("text-anchor") ?? "start";
	return { x, y, rotation, anchor };
}
