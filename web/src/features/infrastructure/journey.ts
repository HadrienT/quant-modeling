import { type JourneyNode, NODES } from "./journeyNodes";

/**
 * A pricing request's journey through the system (issue 404): the edges
 * each step lights up, and a caption per step.
 */

export type Step = {
	edges: [string, string][];
	caption: string;
	lane: "request" | "audit" | "telemetry";
};

export const STEPS: Step[] = [
	{
		lane: "request",
		edges: [["browser", "edge"]],
		caption:
			"The browser sends the pricing request over HTTPS to Cloudflare's edge.",
	},
	{
		lane: "request",
		edges: [["edge", "tunnel"]],
		caption:
			"Cloudflare forwards it through the outbound tunnel: no port is open on the server.",
	},
	{
		lane: "request",
		edges: [
			["tunnel", "nginx"],
			["nginx", "api"],
		],
		caption:
			"nginx hands /api to FastAPI, which checks the token and takes a pricing slot.",
	},
	{
		lane: "request",
		edges: [["api", "pg"]],
		caption:
			"The market snapshot is read from data-ingest's Postgres: close, option chain, forward curve.",
	},
	{
		lane: "request",
		edges: [["pg", "calib"]],
		caption:
			"The surface and the model are calibrated to it, once per snapshot, then cached.",
	},
	{
		lane: "request",
		edges: [
			["calib", "engine"],
			["kernels", "engine"],
		],
		caption:
			"The C++ engine prices the script on a compiled CUDA kernel, on both V100s.",
	},
	{
		lane: "request",
		edges: [
			["engine", "api"],
			["api", "browser"],
		],
		caption: "Price, greeks and risks go back to the page.",
	},
	{
		lane: "audit",
		edges: [
			["api", "spool"],
			["spool", "kafka"],
			["kafka", "sink"],
			["sink", "audit"],
		],
		caption:
			"In parallel, the valuation's audit event: spool, Kafka, the sink, an append-only database.",
	},
	{
		lane: "telemetry",
		edges: [
			["api", "otel"],
			["otel", "obs"],
			["obs", "grafana"],
		],
		caption:
			"Traces, metrics and logs flow to the observability stack, read in Grafana.",
	},
	{
		lane: "audit",
		edges: [["audit", "api"]],
		caption:
			"Replay closes the loop: a recorded valuation is priced again from its inputs and code version.",
	},
];

export const NODE_W = 136;
export const NODE_H = 46;

/** A smooth path between two nodes' facing sides. */
export function edgePath(a: JourneyNode, b: JourneyNode): string {
	const dx = b.x - a.x;
	const dy = b.y - a.y;
	if (Math.abs(dy) < 1) {
		const s = Math.sign(dx);
		const x1 = a.x + (s * NODE_W) / 2;
		const x2 = b.x - (s * NODE_W) / 2;
		return `M${x1},${a.y} L${x2},${b.y}`;
	}
	if (Math.abs(dx) < 1) {
		const s = Math.sign(dy);
		return `M${a.x},${a.y + (s * NODE_H) / 2} L${b.x},${b.y - (s * NODE_H) / 2}`;
	}
	const y1 = a.y + (Math.sign(dy) * NODE_H) / 2;
	const y2 = b.y - (Math.sign(dy) * NODE_H) / 2;
	const my = (y1 + y2) / 2;
	return `M${a.x},${y1} C${a.x},${my} ${b.x},${my} ${b.x},${y2}`;
}

export const NODE_BY_ID = new Map(NODES.map((n) => [n.id, n]));
