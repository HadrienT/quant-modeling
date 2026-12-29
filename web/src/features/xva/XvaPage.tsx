import { Link, useNavigate, useSearch } from "@tanstack/react-router";
import { useXvaNettingSet, useXvaPortfolios } from "@/shared/api";
import { useNavPages } from "@/shared/session";
import { Methodology, ToggleChip, WarningList } from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import {
	ForeignMarketPanel,
	XvaResultHeader,
	XvaResultTabs,
	decodeScript,
} from "@/shared/xva";
import {
	DEFAULT_VIEW,
	type XvaView,
	nettingSetRequest,
	sensitivitiesRequest,
} from "./state";
import { XvaControls } from "./XvaControls";
import { XvaSensitivities } from "./XvaSensitivities";

/**
 * xVA — the counterparty risk of a netting set, from the simulated exposure
 * to the adjustments it prices: CVA, DVA, FVA, ColVA, MVA and KVA, with the
 * collateral and the capital behind them, and their sensitivities. A page to
 * learn from: every step carries its explanation, its formula and its source
 * next to the figures, on market data from the project's own database. The
 * portfolio and its terms live in the URL, so a view is a link.
 */
export default function XvaPage() {
	const { isShown } = useNavPages();
	const search = useSearch({ from: "/xva" });
	const navigate = useNavigate({ from: "/xva" });
	const script = decodeScript(search.script);
	const view: XvaView = {
		// `custom` is one's own script: without one, the default portfolio.
		portfolio:
			search.portfolio === "custom" && !script
				? DEFAULT_VIEW.portfolio
				: (search.portfolio ?? DEFAULT_VIEW.portfolio),
		script,
		counterparty: search.cpty ?? DEFAULT_VIEW.counterparty,
		own: search.own ?? DEFAULT_VIEW.own,
		csa: search.csa ?? DEFAULT_VIEW.csa,
		margin: search.margin ?? DEFAULT_VIEW.margin,
		threshold: search.threshold ?? DEFAULT_VIEW.threshold,
		mta: search.mta ?? DEFAULT_VIEW.mta,
		mpor: search.mpor ?? DEFAULT_VIEW.mpor,
		flows: search.flows ?? DEFAULT_VIEW.flows,
		wwr: search.wwr ?? DEFAULT_VIEW.wwr,
		funding: search.funding ?? DEFAULT_VIEW.funding,
		paths: search.paths ?? DEFAULT_VIEW.paths,
		leverage: search.leverage ?? DEFAULT_VIEW.leverage,
		two_curves: search.two_curves ?? DEFAULT_VIEW.two_curves,
	};
	const tab = search.tab ?? "exposure";
	const set = (patch: Partial<XvaView>) =>
		navigate({
			search: (prev) => ({
				...prev,
				// A portfolio of scripts has no leverage exposure, one in dollars
				// no euro curve.
				...("portfolio" in patch
					? { leverage: undefined, two_curves: undefined }
					: {}),
				...("counterparty" in patch ? { cpty: patch.counterparty } : {}),
				...Object.fromEntries(
					Object.entries(patch).filter(
						([k]) => k !== "counterparty" && k !== "script",
					),
				),
			}),
		});

	const options = useXvaPortfolios();
	const result = useXvaNettingSet(nettingSetRequest(view));
	const data = result.data;
	const leverageControl = (
		<ToggleChip
			pressed={view.leverage}
			onChange={(leverage) => set({ leverage: leverage || undefined })}
		>
			Compute it
		</ToggleChip>
	);
	const curvesControl = (
		<ToggleChip
			pressed={view.two_curves}
			onChange={(on) => set({ two_curves: on || undefined })}
		>
			Two euro curves
		</ToggleChip>
	);

	return (
		<div className="mx-auto flex max-w-page flex-col gap-4">
			<div className="flex flex-col gap-1">
				<h1 className="text-lg font-semibold text-ink">xVA</h1>
				<p className="text-sm text-ink-secondary">
					What the default of a counterparty, funding, collateral and capital
					cost on a set of interest-rate trades — simulated on today&apos;s swap
					curve, swaption volatilities and credit spreads.
				</p>
				{isShown("/portfolio") && (
					<p className="text-xs text-ink-muted">
						These netting sets are preset. For the trades you booked yourself,
						open a{" "}
						<Link to="/portfolio" className="text-accent hover:underline">
							portfolio
						</Link>{" "}
						and its xVA tab.
					</p>
				)}
			</div>
			{options.error ? (
				<ErrorState error={options.error} onRetry={() => options.refetch()} />
			) : (
				options.data && (
					<XvaControls options={options.data} view={view} onChange={set} />
				)
			)}
			{result.error ? (
				<>
					{/* A link may ask for it where it cannot be computed. */}
					{view.leverage && (
						<div className="flex flex-wrap items-center gap-2 text-sm text-ink-secondary">
							Leverage ratio {leverageControl}
						</div>
					)}
					{view.two_curves && <div>{curvesControl}</div>}
					<ErrorState error={result.error} onRetry={() => result.refetch()} />
				</>
			) : !data ? (
				<ChartSkeleton />
			) : (
				<>
					<XvaResultHeader data={data} />
					<WarningList warnings={data.warnings} />
					{/* A link may ask for it on trades in dollars: the server says
					    that it changes nothing. */}
					{view.two_curves && !data.market.foreign && (
						<div>{curvesControl}</div>
					)}
					{data.market.foreign && (
						<ForeignMarketPanel
							market={data.market.foreign}
							domestic={data.market.currency}
							curvesControl={curvesControl}
						/>
					)}
					<XvaResultTabs
						data={data}
						value={tab}
						onValueChange={(v) =>
							navigate({ search: (prev) => ({ ...prev, tab: v }) })
						}
						leverageControl={leverageControl}
						sensitivities={
							<XvaSensitivities
								key={JSON.stringify(sensitivitiesRequest(view))}
								request={sensitivitiesRequest(view)}
								oneCurve={data.market.foreign?.discount_curve_label != null}
							/>
						}
					/>
					<Methodology id="xva-methodology" sections={data.methodology} />
				</>
			)}
		</div>
	);
}
