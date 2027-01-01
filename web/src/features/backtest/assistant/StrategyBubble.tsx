import { Button } from "@/shared/ui";
import { ScriptProposal } from "./ScriptProposal";
import type { ProposedScript, StrategyMessage } from "./useStrategyChat";

/** The reply's prose: its fenced blocks are drawn apart (the script with its
 * read-back, the question with its options). */
const prose = (text: string) =>
	text.replace(/```[a-z]*\n[\s\S]*?(```|$)/g, "").trim();

/** One message of the strategy chat. A question's options are answers the
 * user can send with one tap; nothing is chosen for them. */
export function StrategyBubble({
	message,
	onAnswer,
	onRun,
	onSignIn,
	running,
	blocked,
	busy,
}: {
	message: StrategyMessage;
	onAnswer: (text: string) => void;
	onRun: (proposal: ProposedScript) => void;
	onSignIn: () => void;
	running: boolean;
	blocked: boolean;
	busy: boolean;
}) {
	if (message.role === "user")
		return (
			<div className="ml-6 self-end rounded-md bg-accent-soft px-3 py-2 text-sm whitespace-pre-wrap text-ink">
				{message.content}
			</div>
		);
	const text = prose(message.content);
	const { question, script, period } = message;
	return (
		<div className="mr-2 flex min-w-0 flex-col gap-2 text-sm text-ink">
			{message.repairing && (
				<p className="text-2xs text-ink-muted">
					The engine rejected the draft: rewriting it…
				</p>
			)}
			{text && <p className="whitespace-pre-wrap">{text}</p>}
			{period && (
				<p className="text-2xs text-ink-secondary">
					Period set:{" "}
					<span className="font-mono">
						{period.start} → {period.end}
					</span>
				</p>
			)}
			{question && (
				<div className="flex flex-col gap-2 rounded-md border border-accent-line p-3">
					<p className="text-sm text-ink">{question.question}</p>
					{question.options.map((option) => (
						<button
							key={option}
							type="button"
							disabled={busy}
							className="min-h-control rounded-sm border border-control-border px-2 py-1 text-left text-xs text-ink-secondary hover:bg-surface-raised disabled:opacity-50 max-sm:min-h-control-lg"
							onClick={() => onAnswer(option)}
						>
							{option}
						</button>
					))}
				</div>
			)}
			{script && (
				<ScriptProposal
					proposal={script}
					onRun={onRun}
					running={running}
					blocked={blocked}
				/>
			)}
			{message.error && (
				<p role="alert" className="text-2xs text-critical">
					{message.error}
				</p>
			)}
			{message.signIn && (
				<Button size="sm" className="self-start" onClick={onSignIn}>
					Sign in
				</Button>
			)}
		</div>
	);
}
