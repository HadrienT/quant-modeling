import { useHealth } from "@/shared/api";
import { cn } from "@/shared/ui";

/**
 * The header's status light (WP 35 lot 7): whether the pricing API answers,
 * the same /health poll as the footer, so nothing new is loaded.
 */
export function ApiStatus() {
	const health = useHealth();
	const state = health.isLoading ? "pending" : health.isError ? "down" : "up";
	return (
		<span
			className="hidden items-center gap-1.5 font-mono text-2xs text-ink-muted xl:flex"
			title={
				state === "up"
					? "The pricing API answers"
					: state === "down"
						? "The pricing API does not answer"
						: "Checking the pricing API"
			}
		>
			<span
				className={cn(
					"size-1.5 rounded-full",
					state === "up" && "bg-good",
					state === "down" && "bg-critical",
					state === "pending" && "bg-ink-muted",
				)}
				aria-hidden="true"
			/>
			API {state === "up" ? "online" : state === "down" ? "down" : "…"}
		</span>
	);
}
