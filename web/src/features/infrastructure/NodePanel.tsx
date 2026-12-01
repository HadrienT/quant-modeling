import { X } from "lucide-react";
import { Button } from "@/shared/ui";
import type { JourneyNode } from "./journeyNodes";
import { REPOS } from "./topology";

/** What one component of the journey does, and where to see it. */
export function NodePanel({
	node,
	onClose,
}: {
	node: JourneyNode;
	onClose: () => void;
}) {
	const repo = REPOS[node.repo];
	const external = node.link?.href.startsWith("http");
	return (
		<aside
			aria-label={node.label}
			className="flex flex-col gap-2 rounded-lg border bg-surface-raised p-4"
			style={{ borderColor: repo.color }}
		>
			<div className="flex items-start gap-2">
				<div className="flex min-w-0 flex-1 flex-col">
					<span className="text-base font-semibold text-ink">{node.label}</span>
					<span className="text-2xs" style={{ color: repo.color }}>
						{repo.name} · {node.sub}
					</span>
				</div>
				<Button size="sm" variant="ghost" aria-label="Close" onClick={onClose}>
					<X className="size-3.5" />
				</Button>
			</div>
			<p className="text-sm text-ink-secondary">{node.detail}</p>
			{node.link && (
				<a
					href={node.link.href}
					className="text-sm text-accent hover:underline"
					{...(external ? { target: "_blank", rel: "noreferrer" } : {})}
				>
					{node.link.label} →
				</a>
			)}
		</aside>
	);
}
