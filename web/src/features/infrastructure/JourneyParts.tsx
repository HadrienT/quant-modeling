import { NODE_H, NODE_W } from "./journey";
import type { JourneyNode } from "./journeyNodes";
import { REPOS } from "./topology";

/** One component of the journey, coloured by its repository. */
export function Node({
	n,
	lit,
	selected,
	onSelect,
}: {
	n: JourneyNode;
	lit: boolean;
	selected: boolean;
	onSelect: () => void;
}) {
	const color = REPOS[n.repo].color;
	return (
		<g
			role="button"
			tabIndex={0}
			aria-label={`${n.label}: ${n.sub}`}
			onClick={onSelect}
			onKeyDown={(e) => (e.key === "Enter" || e.key === " ") && onSelect()}
			className="cursor-pointer outline-none"
		>
			<rect
				x={n.x - NODE_W / 2}
				y={n.y - NODE_H / 2}
				width={NODE_W}
				height={NODE_H}
				rx={9}
				fill="var(--color-surface-raised)"
				stroke={color}
				strokeWidth={selected ? 3 : lit ? 2.2 : 1}
				opacity={lit || selected ? 1 : 0.72}
				style={{ transition: "all 300ms" }}
			/>
			<rect
				x={n.x - NODE_W / 2}
				y={n.y - NODE_H / 2}
				width={5}
				height={NODE_H}
				rx={2}
				fill={color}
			/>
			<text
				x={n.x + 3}
				y={n.y - 3}
				textAnchor="middle"
				fontSize={13}
				fontWeight={600}
				fill="var(--color-ink)"
			>
				{n.label}
			</text>
			<text
				x={n.x + 3}
				y={n.y + 13}
				textAnchor="middle"
				fontSize={10}
				fill="var(--color-ink-muted)"
			>
				{n.sub}
			</text>
		</g>
	);
}
