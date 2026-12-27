import { useNavigate, useSearch } from "@tanstack/react-router";
import {
	type FrtbPortfolioId,
	type FrtbPortfolios,
	type FrtbResponse,
	type FrtbRulesId,
	useFrtbCapital,
	useFrtbPortfolios,
} from "@/shared/api";
import {
	Card,
	LabelText,
	Methodology,
	Segmented,
	WarningList,
} from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { CapitalHeadline } from "./CapitalHeadline";
import { ClassTable, DefaultRiskTable } from "./ChargeTables";
import { MarketTable, TradesTable } from "./InputTables";
import { RuleSetTable } from "./RuleSetTable";

/**
 * FRTB: the capital a bank would hold for the market risk of a small
 * portfolio, under the five texts the library knows. The portfolio and the
 * text live in the URL, so a view is a link; one answer holds every text, so
 * changing it runs nothing.
 */
export default function FrtbPage() {
	const search = useSearch({ from: "/frtb" });
	const navigate = useNavigate({ from: "/frtb" });
	const portfolio = search.portfolio ?? "desk";
	const options = useFrtbPortfolios();
	const result = useFrtbCapital({ portfolio });

	return (
		<div className="mx-auto flex w-full max-w-page flex-col gap-4">
			<div className="flex flex-col gap-1">
				<h1 className="text-xl font-semibold text-ink">
					Market risk capital, FRTB
				</h1>
				<p className="text-sm text-ink-secondary">
					What a bank would hold against the market risk of a portfolio, under
					the standardised approach of five texts.
				</p>
			</div>
			{result.error ? (
				<ErrorState error={result.error} onRetry={() => result.refetch()} />
			) : result.data ? (
				<FrtbResult
					data={result.data}
					options={options.data}
					portfolio={portfolio}
					rules={search.rules ?? "BASEL"}
					onPortfolio={(p) =>
						navigate({ search: (prev) => ({ ...prev, portfolio: p }) })
					}
					onRules={(rules) =>
						navigate({ search: (prev) => ({ ...prev, rules }) })
					}
				/>
			) : (
				<ChartSkeleton />
			)}
		</div>
	);
}

export function FrtbResult({
	data,
	options,
	portfolio,
	rules,
	onPortfolio,
	onRules,
}: {
	data: FrtbResponse;
	options: FrtbPortfolios | undefined;
	portfolio: FrtbPortfolioId;
	rules: FrtbRulesId;
	onPortfolio: (p: FrtbPortfolioId) => void;
	onRules: (r: FrtbRulesId) => void;
}) {
	const capital =
		data.capital.find((c) => c.rules === rules) ?? data.capital[0];
	const shown = options?.portfolios.find((p) => p.id === portfolio);
	if (!capital) return null;
	return (
		<>
			<Card className="flex flex-col gap-3">
				<div className="flex flex-wrap gap-x-6 gap-y-3">
					{options && (
						<div className="flex max-w-full flex-col gap-1.5">
							<LabelText>Portfolio</LabelText>
							<Segmented
								label="Portfolio"
								options={options.portfolios.map((p) => ({
									value: p.id,
									label: p.label,
								}))}
								value={portfolio}
								onChange={onPortfolio}
							/>
						</div>
					)}
					<div className="flex max-w-full flex-col gap-1.5">
						<LabelText>Rule set</LabelText>
						<Segmented
							label="Rule set"
							options={data.capital.map((c) => ({
								value: c.rules,
								label: c.label,
								title: c.text,
							}))}
							value={capital.rules}
							onChange={onRules}
						/>
					</div>
				</div>
				{shown && (
					<p className="max-w-prose text-sm leading-relaxed text-ink-secondary">
						{shown.lesson}
					</p>
				)}
			</Card>
			<WarningList warnings={data.warnings} />
			<div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
				<CapitalHeadline capital={capital} data={data} />
				<RuleSetTable capital={data.capital} selected={capital.rules} />
				<ClassTable capital={capital} />
				<DefaultRiskTable capital={capital} />
			</div>
			<TradesTable trades={data.trades} />
			<MarketTable market={data.market} />
			<Methodology id="frtb-methodology" sections={data.methodology} />
		</>
	);
}
