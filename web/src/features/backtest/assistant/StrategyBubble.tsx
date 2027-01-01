import { Button } from "@/shared/ui";
import { QuestionForm } from "./QuestionForm";
import { type RunsOn, ScriptProposal } from "./ScriptProposal";
import type { ProposedScript, StrategyMessage } from "./useStrategyChat";

/** The reply's prose: its fenced blocks are drawn apart (the script with its
 * read-back, the questions with their options). A block tagged `text` (a draft
 * quoted in a summary) is part of the prose. */
const prose = (text: string) =>
	text
		.replace(/```text\n([\s\S]*?)(```|$)/g, "$1")
		.replace(/```[a-z]*\n[\s\S]*?(```|$)/g, "")
		.trim();

/** One message of the strategy chat. */
export function StrategyBubble({
	message,
	onAnswer,
	onRun,
	runsOn,
	onSignIn,
	running,
	blocked,
	busy,
}: {
	message: StrategyMessage;
	onAnswer: (text: string) => void;
	onRun: (proposal: ProposedScript) => void;
	runsOn: RunsOn;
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
				<QuestionForm
					questions={question.questions}
					disabled={busy}
					onAnswer={onAnswer}
				/>
			)}
			{script && (
				<ScriptProposal
					proposal={script}
					onRun={onRun}
					runsOn={runsOn}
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
