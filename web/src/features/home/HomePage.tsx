import { Link } from "@tanstack/react-router";
import { ArrowRight } from "lucide-react";
import { useNavPages } from "@/shared/session";
import { Disclaimer, buttonVariants } from "@/shared/ui";
import { FeatureGrid } from "./FeatureGrid";
import { HeroPrice } from "./HeroPrice";
import HeroSurface from "./HeroSurface";
import { SiteFigures } from "./SiteFigures";
import { StartingPoints } from "./StartingPoints";

/**
 * The front door: what the site is, why it is different, where to start.
 * Every link to a page follows the admin panel, like the navigation: a page
 * hidden from visitors is not offered to them here either.
 */
export default function HomePage() {
	const { isShown } = useNavPages();
	return (
		<div className="mx-auto flex max-w-7xl flex-col gap-10 py-4 sm:py-8 lg:px-4">
			<section className="grid grid-cols-1 items-center gap-6 lg:grid-cols-2">
				<div className="flex flex-col gap-5">
					<p className="font-mono text-xs tracking-widest text-accent uppercase">
						Open-source derivatives pricing
					</p>
					<h1 className="text-3xl leading-tight font-semibold tracking-tight text-ink sm:text-5xl sm:leading-[1.08]">
						From a C++ pricing library to your browser.
					</h1>
					<p className="max-w-xl text-base leading-relaxed text-ink-secondary">
						Closed forms and Monte Carlo, calibrated local and stochastic
						volatility, a payoff scripting language and GPU Monte Carlo. Every
						number comes with its model and its inputs.
					</p>
					{(isShown("/price") || isShown("/scripting")) && (
						<div className="flex flex-wrap gap-2">
							{isShown("/price") && (
								<Link to="/price" className={buttonVariants({ size: "lg" })}>
									Price an option
									<ArrowRight className="size-4" />
								</Link>
							)}
							{isShown("/scripting") && (
								<Link
									to="/scripting"
									className={buttonVariants({
										size: "lg",
										variant: isShown("/price") ? "secondary" : "primary",
									})}
								>
									Script a payoff
									{!isShown("/price") && <ArrowRight className="size-4" />}
								</Link>
							)}
						</div>
					)}
					<p className="text-xs text-ink-muted">
						No account needed. Signing in keeps your portfolios and backtest
						runs on the server.
					</p>
					<HeroPrice />
				</div>
				<HeroSurface />
			</section>

			<StartingPoints />

			<FeatureGrid />

			<SiteFigures />

			<Disclaimer />
		</div>
	);
}
