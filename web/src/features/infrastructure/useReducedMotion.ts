import { useEffect, useState } from "react";

/** The visitor's "reduce motion" setting: no packets then. */
export function useReducedMotion(): boolean {
	const query = "(prefers-reduced-motion: reduce)";
	const [reduced, setReduced] = useState(
		() => typeof window !== "undefined" && window.matchMedia?.(query).matches,
	);
	useEffect(() => {
		const m = window.matchMedia?.(query);
		const on = () => setReduced(m.matches);
		m?.addEventListener?.("change", on);
		return () => m?.removeEventListener?.("change", on);
	}, []);
	return Boolean(reduced);
}
