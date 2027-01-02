import type { ReactNode } from "react";

/** A link to the text or the report a figure comes from, in a new tab. */
export function SourceLink({
	url,
	children,
}: {
	url: string;
	children: ReactNode;
}) {
	return (
		<a
			href={url}
			target="_blank"
			rel="noreferrer"
			className="text-xs text-accent underline-offset-2 hover:underline"
		>
			{children}
		</a>
	);
}
