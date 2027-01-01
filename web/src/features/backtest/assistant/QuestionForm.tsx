import { useId, useState } from "react";
import { Button } from "@/shared/ui";
import type { AskedQuestion } from "./useStrategyChat";

/** Offered under every question: the choice handed over, in the user's words. */
const DELEGATE = "You choose";
const OPTION =
	"min-h-control rounded-sm border border-control-border px-2 py-1 text-left text-xs text-ink-secondary hover:bg-surface-raised max-sm:min-h-control-lg";

/**
 * What the assistant needs to know, all at once. One question is answered with
 * one tap. Several wait for each answer, then go in one message; nothing is
 * chosen for the user unless they say so. The message box still takes an answer
 * in their own words.
 */
export function QuestionForm({
	questions,
	disabled,
	onAnswer,
}: {
	questions: AskedQuestion["questions"];
	disabled: boolean;
	onAnswer: (text: string) => void;
}) {
	const [answers, setAnswers] = useState<Record<number, string>>({});
	const id = useId();
	const several = questions.length > 1;
	const left = questions.filter((_, i) => !answers[i]).length;
	return (
		<div className="flex flex-col gap-4 rounded-md border border-accent-line p-3">
			{questions.map(({ question, options }, i) => (
				<div
					key={i}
					role="group"
					aria-label={question}
					className="flex flex-col gap-2"
				>
					<p className="text-sm text-ink">
						{several && <span className="font-mono">{i + 1}. </span>}
						{question}
					</p>
					{[...options, DELEGATE].map((option) =>
						several ? (
							<label
								key={option}
								className={`${OPTION} flex cursor-pointer items-center gap-2`}
							>
								<input
									type="radio"
									name={`${id}-${i}`}
									className="accent-accent"
									disabled={disabled}
									checked={answers[i] === option}
									onChange={() => setAnswers((a) => ({ ...a, [i]: option }))}
								/>
								{option}
							</label>
						) : (
							<button
								key={option}
								type="button"
								disabled={disabled}
								className={`${OPTION} disabled:opacity-50`}
								onClick={() => onAnswer(option)}
							>
								{option}
							</button>
						),
					)}
				</div>
			))}
			{several && (
				<div className="flex flex-wrap items-center gap-3">
					<Button
						size="sm"
						disabled={disabled || left > 0}
						onClick={() =>
							onAnswer(
								questions.map((_, i) => `${i + 1}. ${answers[i]}`).join("\n"),
							)
						}
					>
						Send the answers
					</Button>
					<span className="text-2xs text-ink-muted">
						{left > 0
							? `${left} left, or answer in your own words below`
							: "All answered"}
					</span>
				</div>
			)}
		</div>
	);
}
