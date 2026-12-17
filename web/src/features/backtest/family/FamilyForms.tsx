import { useState } from "react";
import {
	type ResearchFamily,
	useCloseFamily,
	useOpenFamily,
} from "@/shared/api";
import { Button, Field } from "@/shared/ui";

function Failure({ message }: { message: string | undefined }) {
	if (!message) return null;
	return <p className="text-xs text-critical">{message}</p>;
}

/** Open a family for a new research question; the page then runs in it. */
export function NewFamilyForm({
	onOpened,
	onCancel,
}: {
	onOpened: (family: ResearchFamily) => void;
	onCancel: () => void;
}) {
	const [name, setName] = useState("");
	const [question, setQuestion] = useState("");
	const open = useOpenFamily();
	const blank = name.trim() === "";

	return (
		<form
			aria-label="New research family"
			className="flex flex-col gap-3 rounded-sm border border-hairline bg-surface-raised p-3"
			onSubmit={(e) => {
				e.preventDefault();
				if (blank) return;
				open.mutate(
					{ name: name.trim(), question: question.trim() },
					{ onSuccess: onOpened },
				);
			}}
		>
			<div className="grid grid-cols-1 gap-3 md:grid-cols-[minmax(0,1fr)_minmax(0,2fr)]">
				<Field
					label="Name"
					hint="e.g. 12-1 momentum on the S&P 500"
					maxLength={120}
					value={name}
					onChange={(e) => setName(e.target.value)}
				/>
				<Field
					label="Research question"
					hint="what the family's trials test, for the record"
					maxLength={2000}
					value={question}
					onChange={(e) => setQuestion(e.target.value)}
				/>
			</div>
			<Failure message={open.error?.message} />
			<div className="flex flex-wrap gap-2">
				<Button type="submit" disabled={blank || open.isPending}>
					Open family
				</Button>
				<Button type="button" variant="ghost" onClick={onCancel}>
					Cancel
				</Button>
			</div>
		</form>
	);
}

/** Close a family: it takes no new trial, and every trial it holds stays
 * and keeps counting (ADR-014: a family is closed, never shrunk). */
export function CloseFamilyForm({
	family,
	onClosed,
	onCancel,
}: {
	family: ResearchFamily;
	onClosed: () => void;
	onCancel: () => void;
}) {
	const [reason, setReason] = useState("");
	const close = useCloseFamily();

	return (
		<form
			aria-label="Close the research family"
			className="flex flex-col gap-3 rounded-sm border border-hairline bg-surface-raised p-3"
			onSubmit={(e) => {
				e.preventDefault();
				close.mutate(
					{ id: family.id, reason: reason.trim() },
					{ onSuccess: onClosed },
				);
			}}
		>
			<p className="text-xs text-ink-secondary">
				Closing <span className="text-ink">{family.name}</span> keeps its{" "}
				<span className="font-mono text-ink">{family.trials}</span> trials in
				the ledger and takes no new one.
				{family.default && " A new default family is opened for the next runs."}
			</p>
			<Field
				label="Reason"
				hint="optional, recorded with the closure"
				maxLength={500}
				value={reason}
				onChange={(e) => setReason(e.target.value)}
			/>
			<Failure message={close.error?.message} />
			<div className="flex flex-wrap gap-2">
				<Button type="submit" disabled={close.isPending}>
					Close family
				</Button>
				<Button type="button" variant="ghost" onClick={onCancel}>
					Cancel
				</Button>
			</div>
		</form>
	);
}
