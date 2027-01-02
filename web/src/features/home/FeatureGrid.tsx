import { Link } from "@tanstack/react-router";
import {
	ArrowLeftRight,
	BookOpen,
	Braces,
	Briefcase,
	Building2,
	Calculator,
	ChartCandlestick,
	EyeOff,
	History,
	Layers,
	NotebookText,
	Scale,
	ShieldAlert,
	Waves,
	type LucideIcon,
} from "lucide-react";
import { useNavPages } from "@/shared/session";
import { SectionLabel, cn } from "@/shared/ui";

type Feature = {
	to:
		| "/visualize"
		| "/price"
		| "/scripting"
		| "/market"
		| "/credit"
		| "/market-making"
		| "/xva"
		| "/frtb"
		| "/desk"
		| "/simulation"
		| "/portfolio"
		| "/backtest"
		| "/products";
	title: string;
	text: string;
	icon: LucideIcon;
};

const FEATURES: Feature[] = [
	{
		to: "/price",
		title: "Pricing",
		icon: Calculator,
		text: "The product catalogue under analytic and Monte Carlo engines, on CPU or GPU, with greeks, convergence diagnostics and model comparison.",
	},
	{
		to: "/scripting",
		title: "Scripting",
		icon: Braces,
		text: "Write a payoff in a small language, priced on the CPU or compiled for the GPU. An assistant drafts scripts, which the real parser checks first.",
	},
	{
		to: "/market",
		title: "Market",
		icon: ChartCandlestick,
		text: "Prices, rate curves, FX, and implied and local volatility surfaces built from option chains in the site's own database.",
	},
	{
		to: "/credit",
		title: "Credit",
		icon: Building2,
		text: "Credit spreads by rating, the hazard rates they imply, and company statements with a structural default model.",
	},
	{
		to: "/market-making",
		title: "Market Making",
		icon: ArrowLeftRight,
		text: "A market maker on paper, on a live order book: what it earns on the spread, what the price moves and the fees take back, minute by minute.",
	},
	{
		to: "/xva",
		title: "xVA",
		icon: ShieldAlert,
		text: "The counterparty risk of a netting set of rate trades: simulated exposure, CVA, DVA, FVA, margin and capital, with their sensitivities by adjoint differentiation.",
	},
	{
		to: "/frtb",
		title: "FRTB",
		icon: Scale,
		text: "The market risk capital of a trial portfolio under the standardised approach of Basel, the EU, the UK and the US, charge by charge.",
	},
	{
		to: "/desk",
		title: "Exotic desk",
		icon: NotebookText,
		text: "A simulated ladder of autocallables hedged on real closes: each session's P&L by cause, and what stays unexplained.",
	},
	{
		to: "/visualize",
		title: "Strategies",
		icon: Layers,
		text: "Assemble an option strategy leg by leg and read its payoff and greeks at a glance.",
	},
	{
		to: "/simulation",
		title: "Simulation",
		icon: Waves,
		text: "Simulate Black–Scholes, SABR, local vol, Heston and SLV paths, each calibrated to a ticker's option surface.",
	},
	{
		to: "/portfolio",
		title: "Portfolio",
		icon: Briefcase,
		text: "Book trades, mark derivatives every day, and follow P&L, greeks per underlying and the xVA of each netting set.",
	},
	{
		to: "/backtest",
		title: "Backtest",
		icon: History,
		text: "Run an allocation strategy on real prices, net of costs, with a confidence interval on every figure and tests against overfitting.",
	},
	{
		to: "/products",
		title: "Product reference",
		icon: BookOpen,
		text: "Each product documented: payoff, model assumptions, and the paper or textbook it comes from.",
	},
];

/**
 * The tiles, in the order of the spaces (WP 28), follow the admin panel like
 * the navigation does: a page hidden from visitors has no tile for them, and
 * an administrator sees its tile faded and labelled.
 */
export function FeatureGrid() {
	const { groups, isHidden } = useNavPages();
	const tiles = groups.flatMap((g) =>
		g.pages.flatMap((p) =>
			FEATURES.filter((f) => f.to === p.path).map((f) => ({
				feature: f,
				space: g.label,
			})),
		),
	);
	if (tiles.length === 0) return null;
	return (
		<section className="flex flex-col gap-3">
			<div className="flex items-baseline justify-between gap-4">
				<h2>
					<SectionLabel>Modules</SectionLabel>
				</h2>
				<span className="hidden font-mono text-2xs text-ink-muted sm:inline">
					⌘K to jump to any page
				</span>
			</div>
			<ul className="grid grid-cols-1 gap-px border border-hairline bg-hairline sm:grid-cols-2 xl:grid-cols-3">
				{tiles.map((t) => (
					<FeatureTile
						key={t.feature.to}
						feature={t.feature}
						space={t.space}
						hidden={isHidden(t.feature.to)}
					/>
				))}
			</ul>
		</section>
	);
}

function FeatureTile({
	feature: f,
	space,
	hidden,
}: {
	feature: Feature;
	space: string;
	hidden: boolean;
}) {
	return (
		<li className="flex bg-surface">
			<Link
				to={f.to}
				title={hidden ? "Hidden from visitors" : undefined}
				className={cn(
					"group flex min-h-32 w-full flex-col gap-2 p-4 transition-colors hover:bg-surface-raised sm:p-5",
					hidden && "opacity-60",
				)}
			>
				<span className="flex items-center justify-between gap-2 font-mono text-2xs tracking-wide uppercase">
					<span className="text-accent">{space}</span>
					{hidden ? (
						<span className="flex items-center gap-1 text-ink-muted normal-case">
							<EyeOff className="size-3" aria-hidden="true" />
							Hidden from visitors
						</span>
					) : (
						<f.icon
							className="size-3.5 text-ink-muted transition-colors group-hover:text-accent"
							aria-hidden="true"
						/>
					)}
				</span>
				<span className="text-base font-semibold text-ink">{f.title}</span>
				<span className="text-sm leading-relaxed text-ink-secondary">
					{f.text}
				</span>
			</Link>
		</li>
	);
}
