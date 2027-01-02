import { useNavigate, useSearch } from "@tanstack/react-router";
import {
	type FrtbResponse,
	type FrtbRulesId,
	useFrtbCapital,
	useFrtbPortfolios,
} from "@/shared/api";
import {
	Card,
	LabelText,
	Methodology,
	PanelHeader,
	Segmented,
	WarningList,
} from "@/shared/ui";
import { ChartSkeleton, ErrorState } from "@/shared/ui/states";
import { CapitalHeadline } from "./CapitalHeadline";
import { ClassTable, DefaultRiskTable } from "./ChargeTables";
import { MarketTable, TradesTable } from "./InputTables";
import { RuleSetTable } from "./RuleSetTable";
import { TRUST_ID } from "./trust";
import { TrustPanel } from "./TrustPanel";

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
	const rules = search.rules ?? "BASEL";
	const lesson = options.data?.portfolios.find(
		(p) => p.id === portfolio,
	)?.lesson;

	return (
		<div className="mx-auto flex w-full max-w-page flex-col gap-4">
			<div className="flex flex-col gap-1">
				<h1 className="text-xl font-semibold text-ink">
					Market risk capital, FRTB
				</h1>
				<p className="text-sm text-ink-secondary">
					What a bank must keep to absorb the losses of a portfolio, under five
					versions of one standard.
				</p>
			</div>
			<Card className="flex flex-col p-0">
				<PanelHeader label="What this page does" />
				<p className="max-w-prose p-4 text-sm leading-relaxed text-ink">
					A bank must keep own funds to absorb what it could lose on its trades.
					The FRTB (Fundamental Review of the Trading Book) is the international
					standard that says how much, and each jurisdiction adapted it. This
					page applies five versions of it to four small portfolios written for
					the purpose. The result is a regulatory amount, not a price nor a
					forecast of loss.{" "}
					{options.data && (
						<a className="text-accent hover:underline" href={`#${TRUST_ID}`}>
							How far to trust these figures
						</a>
					)}
				</p>
			</Card>
			<Card className="flex flex-col gap-3">
				<div className="flex flex-wrap gap-x-6 gap-y-3">
					{options.data && (
						<div className="flex max-w-full flex-col gap-1.5">
							<LabelText>Portfolio</LabelText>
							<Segmented
								label="Portfolio"
								options={options.data.portfolios.map((p) => ({
									value: p.id,
									label: p.label,
								}))}
								value={portfolio}
								onChange={(p) =>
									navigate({ search: (prev) => ({ ...prev, portfolio: p }) })
								}
							/>
						</div>
					)}
					{result.data && (
						<div className="flex max-w-full flex-col gap-1.5">
							<LabelText>Rule set</LabelText>
							<Segmented
								label="Rule set"
								options={result.data.capital.map((c) => ({
									value: c.rules,
									label: c.label,
									title: c.text,
								}))}
								value={rules}
								onChange={(r) =>
									navigate({ search: (prev) => ({ ...prev, rules: r }) })
								}
							/>
						</div>
					)}
				</div>
				{options.error && (
					<ErrorState error={options.error} onRetry={() => options.refetch()} />
				)}
				{lesson && (
					<p className="max-w-prose text-sm leading-relaxed text-ink-secondary">
						{lesson}
					</p>
				)}
			</Card>
			{result.error ? (
				<ErrorState error={result.error} onRetry={() => result.refetch()} />
			) : result.data?.portfolio === portfolio ? (
				<FrtbResult data={result.data} rules={rules} />
			) : (
				// The last portfolio's figures, kept for the rule sets only, must
				// not be read under this one's name.
				<ChartSkeleton />
			)}
			{options.data && <TrustPanel info={options.data} />}
			{result.data?.portfolio === portfolio && (
				<Methodology id="frtb-methodology" sections={result.data.methodology} />
			)}
		</div>
	);
}

function FrtbResult({
	data,
	rules,
}: {
	data: FrtbResponse;
	rules: FrtbRulesId;
}) {
	const capital = data.capital.find((c) => c.rules === rules);
	if (!capital) return null;
	return (
		<>
			<WarningList warnings={data.warnings} />
			<div className="grid grid-cols-1 gap-4 lg:grid-cols-2">
				<CapitalHeadline capital={capital} data={data} />
				<RuleSetTable capital={data.capital} selected={capital.rules} />
				<ClassTable capital={capital} />
				<DefaultRiskTable capital={capital} />
			</div>
			<TradesTable trades={data.trades} />
			<MarketTable market={data.market} />
		</>
	);
}
