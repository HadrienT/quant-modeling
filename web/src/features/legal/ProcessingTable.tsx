/**
 * What the site processes, why, on what legal basis (GDPR art. 6) and for how
 * long. Each duration is the one the deployment is set to, not a promise. The
 * audit trail's is not enforced yet: only quant-platform's `migrate.sh maintain`
 * drops partitions and its timer is not installed (quant-platform#33). The first
 * month expires in autumn 2027: past that, without the timer, the page is false.
 *
 *
 * - the user store and portfolios until deletion, then in the nightly archives
 *   of the data volume, kept 14 days (`scripts/backup_data.sh`), longer only while
 *   every new backup fails: the last good ones are not removed then;
 * - the API log file 30 days (`logging_utils.py`), Loki 720 h, Tempo 72 h;
 *   nginx writes its access log inside the container, which a release replaces;
 * - the audit database is to drop whole months 12 months after their end
 *   (quant-platform `AUDIT_RETENTION_MONTHS`), and to keep for 60 months a month
 *   that holds a `trading.*` event, with everything else in it (its migration
 *   `0007_retention_policy.sql`);
 * - the trial ledger is append-only and keyed by a per-account key that the
 *   account's deletion removes (`backtest/ledger.py`), but a `backtest.run`
 *   event holds the username beside the family and the rows (issue 835).
 *
 * `api/tests/test_privacy_claims.py` checks this page against the code: every
 * type of audit event is named here.
 */
const ROWS: { what: string; why: string; basis: string; kept: string }[] = [
	{
		what: "Account: your username and a bcrypt hash of your password, or, with Google, your Google account identifier and email address; the creation date",
		why: "Sign you in",
		basis: "Contract (the service you ask for)",
		kept: "Until you delete the account, then in the nightly backups, normally for up to 14 days",
	},
	{
		what: "Portfolios saved to your account",
		why: "Keep them across devices",
		basis: "Contract",
		kept: "Until you delete them or the account, then in the nightly backups, normally for up to 14 days",
	},
	{
		what: "Messages to the scripting and strategy assistants, with the script you are editing and its last error",
		why: "Write the script you ask for",
		basis: "Contract",
		kept: "Not stored on this server. They are sent to Anthropic, which runs the model (see “Who else sees it”). The audit trail records only that a conversation took place, its length and duration, and whether the scripts were valid",
	},
	{
		what: "A keyed hash of your IP address, when you use the assistant without an account",
		why: "Count the day's free questions",
		basis: "Legitimate interest",
		kept: "The day's count is kept in memory only, and cleared at the first question after midnight UTC. The same hash is in the audit trail (below). Without the server's secret key, the address cannot be recovered from it",
	},
	{
		what: "Web server logs: IP address, time, page or API route, status, browser user agent",
		why: "Operate the site, investigate faults and attacks",
		basis: "Legitimate interest",
		kept: "30 days. The web server's own file, which holds the user agent, is erased at each new release of the site instead",
	},
	{
		what: "Request traces: timing of each step of a request, which may include the IP address and username",
		why: "Diagnose slow or failed requests",
		basis: "Legitimate interest",
		kept: "3 days",
	},
	{
		what: "Research families you open for backtests, with the name and question you give them, and the trial ledger: each backtest run made in a family, with its settings, its script, its strategy fingerprint and its daily returns, or its error",
		why: "Count every trial of a research question, so that the corrections for data snooping in the strategy report are honest",
		basis: "Contract",
		kept: "This ledger cannot be edited, so its entries are never removed, nor are the names and questions of your families, which are kept as you typed them. The ledger does not hold your username, unless you type it there: deleting your account deletes the key that ties them to you. One link remains: the audit trail (below) records most runs with your username, its family and its ledger entries, and each promotion request with your username, its family and, unless the run is not one that can be promoted, the entry promoted and the last entry counted, which can be a failed run, for as long as the audit trail is kept",
	},
	{
		what: "Audit trail: sign-ins (successful or not), account creation and deletion; each request to the API (route, status, duration); the inputs and result of each pricing, each xVA run (with the trades of the portfolio it is run on), each market risk capital and each backtest (with its script); each entry of the trial ledger: its fingerprint, its date, whether the run failed and, when it did not, its research family (without your username, but the record of that backtest holds both); each request to promote a strategy, with its research family and the verdict; a line for each assistant conversation; missing market data; changes made by an administrator. Most entries hold your username when you are signed in, and a keyed hash of your IP address, never the address itself. A sign-in attempt holds the username typed, even when it fails",
		why: "Detect account attacks; reproduce a price or a backtest exactly as it was computed",
		basis: "Legitimate interest",
		kept: "12 to 60 months. Entries are deleted by whole calendar months, normally 12 months after the month ends. The publisher's paper-trading service writes to the same log, and its records are kept 60 months: a month that holds one is kept whole for 60 months after it ends, your entries included. This log cannot be edited, so deleting your account does not remove its earlier entries: they expire on this schedule",
	},
];

export function ProcessingTable() {
	return (
		<div className="-mx-4 overflow-x-auto px-4">
			<table className="w-full min-w-[36rem] border-collapse text-left text-xs">
				<thead className="text-ink">
					<tr className="border-b border-hairline">
						<th className="py-2 pr-3 font-semibold">Data</th>
						<th className="py-2 pr-3 font-semibold">Purpose</th>
						<th className="py-2 pr-3 font-semibold">Legal basis</th>
						<th className="py-2 font-semibold">Kept</th>
					</tr>
				</thead>
				<tbody>
					{ROWS.map((r) => (
						<tr key={r.what} className="border-b border-hairline align-top">
							<td className="py-2 pr-3">{r.what}</td>
							<td className="py-2 pr-3">{r.why}</td>
							<td className="py-2 pr-3">{r.basis}</td>
							<td className="py-2">{r.kept}</td>
						</tr>
					))}
				</tbody>
			</table>
		</div>
	);
}
