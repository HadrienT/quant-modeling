import { useEffect, useRef, useState } from "react";
import { useAssistantStatus } from "@/shared/api";
import { useSessionActions } from "@/shared/session";
import { AiNotice, Button, cn } from "@/shared/ui";
import { StrategyBubble } from "./StrategyBubble";
import type { RunsOn } from "./ScriptProposal";
import { type ProposedScript, useStrategyChat } from "./useStrategyChat";

type ChatPage = Parameters<typeof useStrategyChat>[0];

const STARTERS = [
	"Each month, buy the 10% of S&P 500 members with the best 12-month return, skipping the last month.",
	"Minimum variance of the tickers I choose, on 252 daily returns, no asset above 30%, rebalanced monthly.",
	"Hold SPY and sell each month a one-month call 2% above its price, kept to its expiry, filled halfway between the mid and the bid.",
	"Test a portfolio of low-volatility stocks.",
];

/** Whether the model answers: a dot and a word (the colour is never the
 * only signal), the detail in the title. */
function StatusLine() {
	const q = useAssistantStatus();
	const up = q.data?.state === "up";
	const label = q.isLoading
		? "Checking"
		: !q.data
			? "Unknown"
			: up
				? "Online"
				: q.data.configured
					? "Offline"
					: "Not configured";
	return (
		<span
			role="status"
			title={q.data?.detail}
			className="inline-flex items-center gap-1.5 text-2xs text-ink-secondary"
		>
			<span
				aria-hidden="true"
				className={cn(
					"size-2 rounded-full",
					up ? "bg-good" : q.data?.configured ? "bg-critical" : "bg-ink-muted",
				)}
			/>
			{label}
		</span>
	);
}

/**
 * The strategy assistant (issue 622): a sentence becomes a strategy script
 * of quant-backtest, checked by the engine and read back by it. When the
 * sentence leaves a choice open, it asks. It never runs anything: the user
 * runs a script after confirming its read-back.
 */
export function StrategyChat({
	onRun,
	runsOn,
	running,
	blocked,
	...page
}: {
	onRun: (proposal: ProposedScript) => void;
	runsOn: RunsOn;
	running: boolean;
	/** The page's period cannot be run: a script waits for it. */
	blocked: boolean;
} & ChatPage) {
	const chat = useStrategyChat(page);
	const { setDialogOpen } = useSessionActions();
	const [draft, setDraft] = useState("");
	const bottom = useRef<HTMLDivElement>(null);
	useEffect(() => {
		bottom.current?.scrollIntoView?.({ block: "end" });
	}, [chat.messages]);
	const submit = (text: string) => {
		if (!text.trim() || chat.busy) return;
		setDraft("");
		void chat.send(text);
	};

	return (
		<div className="flex min-w-0 flex-col gap-3 rounded-md border border-hairline bg-surface p-4">
			<div className="flex items-center justify-between">
				<div className="flex items-center gap-3">
					<p className="font-mono text-2xs tracking-wide text-ink-muted uppercase">
						Strategy assistant
					</p>
					<StatusLine />
				</div>
				{chat.messages.length > 0 && (
					<Button size="sm" variant="ghost" onClick={chat.reset}>
						New chat
					</Button>
				)}
			</div>
			<AiNotice />
			<div className="flex max-h-144 min-h-40 flex-col gap-3 overflow-y-auto">
				{chat.messages.length === 0 ? (
					<div className="flex flex-col gap-2">
						<p className="text-2xs text-ink-secondary">
							Describe a strategy in a sentence. I write it in quant-backtest's
							strategy language; the engine checks it and reads it back. When
							your sentence leaves a choice open, I ask rather than choose, all
							at once. Ask me why a draft was refused, or for a summary of what
							we decided. Name the dates you want ("since 2020") and I set the
							period. I compute nothing: you run the script once you agree with
							its read-back.
						</p>
						{STARTERS.map((s) => (
							<button
								key={s}
								type="button"
								className="min-h-control rounded-sm border border-hairline px-2 py-1 text-left text-2xs text-ink-secondary hover:bg-surface-raised max-sm:min-h-control-lg"
								onClick={() => submit(s)}
							>
								{s}
							</button>
						))}
					</div>
				) : (
					chat.messages.map((m) => (
						<StrategyBubble
							key={m.id}
							message={m}
							onAnswer={submit}
							onRun={onRun}
							runsOn={runsOn}
							onSignIn={() => setDialogOpen(true)}
							running={running}
							blocked={blocked}
							busy={chat.busy}
						/>
					))
				)}
				{chat.busy && <p className="text-2xs text-ink-muted">Thinking…</p>}
				<div ref={bottom} />
			</div>
			<form
				className="flex flex-col gap-2"
				onSubmit={(e) => {
					e.preventDefault();
					submit(draft);
				}}
			>
				<textarea
					aria-label="Message to the strategy assistant"
					className="min-h-16 rounded-sm border border-control-border bg-surface-raised px-2 py-1 text-sm text-ink max-sm:text-base"
					placeholder="Describe a strategy, or answer the question…"
					value={draft}
					onChange={(e) => setDraft(e.target.value)}
					onKeyDown={(e) => {
						if (e.key === "Enter" && !e.shiftKey) {
							e.preventDefault();
							submit(draft);
						}
					}}
				/>
				<div className="flex flex-wrap items-center gap-2">
					{chat.busy ? (
						<Button
							type="button"
							variant="secondary"
							size="sm"
							onClick={chat.stop}
						>
							Stop
						</Button>
					) : (
						<Button type="submit" size="sm" disabled={!draft.trim()}>
							Send
						</Button>
					)}
					{chat.remaining !== null && (
						<p className="text-2xs text-ink-muted">
							{chat.remaining === 0
								? "No free question left today: sign in to continue."
								: `${chat.remaining} free ${chat.remaining === 1 ? "question" : "questions"} left today without an account.`}
						</p>
					)}
				</div>
			</form>
		</div>
	);
}
