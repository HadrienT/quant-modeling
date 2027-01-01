import { useCallback, useRef, useState } from "react";
import { ApiError, streamStrategyChat } from "@/shared/api";
import type { StrategyEvent } from "@/shared/api";
import { type Period, periodProblem } from "../state";

export type ProposedScript = Extract<StrategyEvent, { type: "script" }>;
export type AskedQuestion = Extract<StrategyEvent, { type: "question" }>;

export type StrategyMessage = {
	id: number;
	role: "user" | "assistant";
	content: string;
	/** Assistant only: the script of the reply, once the engine checked it. */
	script?: ProposedScript;
	/** Assistant only: what it needs to know before writing a script. */
	question?: AskedQuestion;
	/** Assistant only: the period it set, as the page's fields now show it. */
	period?: Period;
	/** Assistant only: set while a rejected draft is being rewritten. */
	repairing?: boolean;
	/** Assistant only: why the last run of its script failed. */
	failure?: string;
	/** Assistant only: the request failed. */
	error?: string;
	/** Assistant only: lifted by signing in (free questions used up). */
	signIn?: boolean;
};

/** What the assistant is told of a turn: its own reply, and what the page said
 * of it, so that it can answer "why was it refused?" or sum up a failure. */
function told({ content, script, failure }: StrategyMessage): string {
	const notes: string[] = [];
	if (script && !script.valid)
		notes.push(
			"[The page refused this draft]",
			...script.errors.map(
				(e) => `line ${e.line}, column ${e.column}: ${e.message}`,
			),
		);
	if (failure) notes.push("[The run of this script failed]", failure);
	return [content, ...notes].join("\n").slice(0, MAX_CONTENT);
}

const MAX_HISTORY = 20;
/** The longest message the API takes. */
const MAX_CONTENT = 8_000;
/** Error code of the 429 that ends a visitor's free questions. */
const QUOTA_EXHAUSTED = "anonymous_quota_exhausted";

/**
 * One conversation with the strategy assistant (api/app/assistant/strategy).
 * `currentScript` is the last valid script of the conversation: sent with each
 * turn, so a follow-up ("make it quarterly") changes it. `period` is what the
 * page's date fields hold; when the user asks for other dates, `onPeriod`
 * receives them. `failure` is why the last run failed, told to the assistant
 * with the script it gave.
 */
export function useStrategyChat({
	period,
	bounds,
	failure,
	onPeriod,
}: {
	period: Period;
	bounds: { first: string; last: string };
	failure: string | null;
	onPeriod: (next: Period) => void;
}) {
	const [messages, setMessages] = useState<StrategyMessage[]>([]);
	const [busy, setBusy] = useState(false);
	const [remaining, setRemaining] = useState<number | null>(null);
	const abort = useRef<AbortController | null>(null);
	const nextId = useRef(1);
	const transcript = useRef<StrategyMessage[]>([]);
	transcript.current = messages;
	const page = useRef({ period, bounds, failure, onPeriod });
	page.current = { period, bounds, failure, onPeriod };

	const patchLast = useCallback(
		(patch: (m: StrategyMessage) => StrategyMessage) =>
			setMessages((all) => {
				const last = all[all.length - 1];
				return last ? [...all.slice(0, -1), patch(last)] : all;
			}),
		[],
	);

	const send = useCallback(
		async (text: string) => {
			const content = text.trim();
			if (!content || abort.current) return;
			const before = transcript.current.filter((m) => !m.error);
			const holder = [...before].reverse().find((m) => m.script?.valid);
			const current = holder?.script?.script;
			const failed = page.current.failure;
			const turns = before.map((m) =>
				m === holder && failed ? { ...m, failure: failed } : m,
			);
			const history = [...turns, { role: "user" as const, content }].slice(
				-MAX_HISTORY,
			);
			setMessages((all) => [
				...all,
				{ id: nextId.current++, role: "user", content },
				{ id: nextId.current++, role: "assistant", content: "" },
			]);
			const ctrl = new AbortController();
			abort.current = ctrl;
			setBusy(true);
			let left: number | null = null;
			const apply = (ev: StrategyEvent) => {
				if (ev.type === "quota") left = ev.remaining;
				else if (ev.type === "delta")
					patchLast((m) => ({
						...m,
						content: m.content + ev.text,
						repairing: false,
					}));
				else if (ev.type === "retry")
					patchLast((m) => ({ ...m, content: "", repairing: true }));
				else if (ev.type === "script") patchLast((m) => ({ ...m, script: ev }));
				else if (ev.type === "period") {
					const held = page.current.period;
					const next = {
						start: ev.start ?? held.start,
						end: ev.end ?? held.end,
					};
					page.current.onPeriod(next);
					patchLast((m) => ({ ...m, period: next }));
				} else if (ev.type === "question")
					patchLast((m) => ({ ...m, question: ev }));
				else if (ev.type === "error")
					patchLast((m) => ({ ...m, error: ev.message }));
			};
			try {
				const request = {
					messages: history.map((m) => ({
						role: m.role,
						content: told(m as StrategyMessage),
					})),
					current_script: current ?? null,
					// Dates being typed are not sent: the API would refuse them.
					period: periodProblem(page.current.period, page.current.bounds)
						? null
						: { ...page.current.period, ...page.current.bounds },
				};
				for await (const ev of streamStrategyChat(request, ctrl.signal))
					apply(ev);
			} catch (e) {
				const err = ApiError.from(e);
				if (err.code === QUOTA_EXHAUSTED) {
					left = 0;
					patchLast((m) => ({ ...m, error: err.message, signIn: true }));
				} else if (err.kind !== "abort") {
					patchLast((m) => ({ ...m, error: err.message }));
				}
			} finally {
				setRemaining(left);
				abort.current = null;
				setBusy(false);
				patchLast((m) => ({ ...m, repairing: false }));
			}
		},
		[patchLast],
	);

	const stop = useCallback(() => abort.current?.abort(), []);
	const reset = useCallback(() => {
		abort.current?.abort();
		setMessages([]);
	}, []);

	return { messages, busy, remaining, send, stop, reset };
}
