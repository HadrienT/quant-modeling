import { Check, Send, X } from "lucide-react";
import { type ReactNode, useEffect } from "react";
import {
	type BacktestPromotion,
	type BacktestPromotionCheck,
	type BacktestStrategyReport,
	usePromoteStrategy,
} from "@/shared/api";
import { useMe, useSessionActions } from "@/shared/session";
import { Button } from "@/shared/ui";

/** Hands the package to the browser as the JSON file quant-trading's
 * `qt strategy register` reads. The text is the server's, saved as it came:
 * `JSON.stringify(p.package)` would write 0.0 as 0, and the file would no
 * longer have the digests the package states (issue 836). */
function downloadPackage(p: BacktestPromotion) {
	if (!p.package_json) return;
	const url = URL.createObjectURL(
		new Blob([p.package_json], { type: "application/json" }),
	);
	const a = document.createElement("a");
	a.href = url;
	a.download = p.filename ?? "promotion.json";
	a.click();
	URL.revokeObjectURL(url);
}

function CheckRow({ check }: { check: BacktestPromotionCheck }) {
	return (
		<li className="flex gap-2 py-1.5">
			<span
				className={check.passed ? "text-good" : "text-critical"}
				aria-label={check.passed ? "Passed" : "Failed"}
			>
				{check.passed ? (
					<Check className="mt-0.5 size-3.5" />
				) : (
					<X className="mt-0.5 size-3.5" />
				)}
			</span>
			<div className="flex min-w-0 flex-col gap-0.5">
				<span className="text-xs text-ink">
					{check.label}
					{check.kind === "integrity" && (
						<span className="ml-2 font-mono text-2xs text-ink-muted uppercase">
							integrity
						</span>
					)}
				</span>
				<span className="text-2xs break-words text-ink-secondary">
					{check.detail}
				</span>
				{check.source && (
					<span className="text-2xs text-ink-muted">{check.source}</span>
				)}
			</div>
		</li>
	);
}

type Family = NonNullable<BacktestStrategyReport["family"]>;

function Frame({
	action,
	children,
}: {
	action?: ReactNode;
	children: ReactNode;
}) {
	return (
		<section
			aria-label="Promotion to quant-trading"
			className="flex flex-col rounded-md border border-hairline bg-surface"
		>
			<header className="flex flex-col gap-2 border-b border-hairline px-4 py-2 sm:flex-row sm:items-center sm:justify-between">
				<div className="flex min-w-0 flex-col">
					<h3 className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
						Promotion to quant-trading
					</h3>
					<p className="text-xs text-ink-secondary">
						A frozen package of the script, this report and the build that
						validated it, built only when every criterion holds.
					</p>
				</div>
				{action}
			</header>
			<div className="flex flex-col gap-2 px-4 py-3 text-xs">{children}</div>
		</section>
	);
}

function Outcome({ result }: { result: BacktestPromotion }) {
	return (
		<>
			<p className={result.promotable ? "text-ink" : "text-critical"}>
				{result.promotable
					? "Every criterion holds: the package was downloaded."
					: result.refusal}
			</p>
			<ul className="flex flex-col divide-y divide-hairline">
				{result.checks.map((c) => (
					<CheckRow key={c.key} check={c} />
				))}
			</ul>
			{result.promotable && (
				<div className="flex flex-col gap-2 sm:flex-row sm:items-center">
					<Button
						size="sm"
						variant="secondary"
						className="self-start max-sm:h-control-lg"
						onClick={() => downloadPackage(result)}
					>
						Download again
					</Button>
					<span className="font-mono text-2xs break-all text-ink-muted">
						package sha256 {result.package_sha256}
					</span>
				</div>
			)}
		</>
	);
}

/** A report of a research family: the check, signed in. */
function FamilyPromotion({ family }: { family: Family }) {
	const me = useMe();
	const { setDialogOpen } = useSessionActions();
	const promote = usePromoteStrategy();
	const result = promote.data;
	useEffect(() => {
		if (result?.promotable) downloadPackage(result);
	}, [result]);
	const trialId = family.trial_ids[0];
	const action =
		me.data != null ? (
			trialId != null && (
				<Button
					size="sm"
					variant="secondary"
					className="shrink-0 max-sm:h-control-lg"
					disabled={promote.isPending}
					onClick={() =>
						promote.mutate({
							familyId: family.family_id,
							trialId,
							upTo: family.up_to,
						})
					}
				>
					<Send className="size-3.5" />
					{promote.isPending ? "Checking…" : "Check and promote"}
				</Button>
			)
		) : (
			<Button
				size="sm"
				variant="secondary"
				className="shrink-0 max-sm:h-control-lg"
				onClick={() => setDialogOpen(true)}
			>
				Sign in to promote
			</Button>
		);
	return (
		<Frame action={action}>
			{promote.error ? (
				<p className="text-critical">{promote.error.message}</p>
			) : result ? (
				<Outcome result={result} />
			) : (
				<p className="text-ink-secondary">
					Trial #{trialId} of the family “{family.family_name}”, against its{" "}
					{family.columns} distinct trial(s) up to row {family.up_to}. The check
					runs the report again, which takes as long as the report did.
				</p>
			)}
		</Frame>
	);
}

/**
 * Promote the strategy of this report to quant-trading (issue 625,
 * ADR-012). The server runs the report again on the research family's
 * ledger and checks the criteria: deflated Sharpe ratio, probability of
 * backtest overfitting, minimum track record length, and what quant-trading
 * would refuse anyway (a later trial left uncounted, a report that does not
 * reproduce, an unclean engine build, a script it does not validate). Every
 * check is shown, passed or failed; the package downloads only when all
 * pass. Nothing is sent to quant-trading from here.
 */
export function PromotePanel({ report }: { report: BacktestStrategyReport }) {
	if (report.family) return <FamilyPromotion family={report.family} />;
	return (
		<Frame>
			<p className="text-ink-secondary">
				A strategy is promoted from a report run in a research family: its
				deflated Sharpe ratio and its probability of backtest overfitting count
				every trial of the family, and a report outside one has neither.
			</p>
		</Frame>
	);
}
