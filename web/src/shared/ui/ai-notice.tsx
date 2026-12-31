/**
 * Said for as long as a chat is open, not only before the first message: the
 * other side is a machine (Regulation (EU) 2024/1689 art. 50(1), and
 * Anthropic's usage policy for consumer-facing chatbots), it can be wrong, it
 * does not advise, and what is typed leaves this server. The policy opens in a
 * new tab: leaving the page would lose the conversation.
 */
export function AiNotice() {
	return (
		<p className="text-2xs text-ink-secondary">
			You are talking to an AI (Claude, by Anthropic), not a person. It can be
			wrong: check what it writes. It does not give investment advice. Your
			messages are sent to Anthropic:{" "}
			<a
				href="/privacy"
				target="_blank"
				rel="noreferrer"
				className="text-accent hover:underline"
			>
				privacy policy
			</a>
			.
		</p>
	);
}
