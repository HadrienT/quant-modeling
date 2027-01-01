import { useQuery } from "@tanstack/react-query";
import { api } from "./client";
import { ApiError } from "./errors";
import type { components } from "./schema.gen";

export type AssistantStatus = components["schemas"]["AssistantStatusResponse"];

/**
 * Whether the assistant can answer (an API key is set and the Anthropic API
 * accepts it), and with which model. Asked again every half minute while the
 * page is open. A failed request is its own state — our API is unreachable,
 * which says nothing about the model.
 */
export function useAssistantStatus() {
	return useQuery<AssistantStatus, ApiError>({
		queryKey: ["assistant", "status"],
		refetchInterval: 30_000,
		staleTime: 15_000,
		retry: false,
		queryFn: async ({ signal }) => {
			const { data, error } = await api.GET("/api/assistant/status", {
				signal,
			});
			if (error !== undefined) throw ApiError.from(error);
			return data;
		},
	});
}

export type ScriptingChatRequest =
	components["schemas"]["ScriptingChatRequest"];

/** One `data:` payload of the assistant's event stream — the shape is
 * documented by api/app/assistant/schemas.py (ScriptingChatEvent). */
export type AssistantEvent =
	/** Not signed in: free questions left today after this one. */
	| { type: "quota"; remaining: number }
	| { type: "delta"; text: string }
	/** The draft was rejected by the parser; a new one follows. */
	| { type: "retry"; attempt: number; error: string }
	| {
			type: "script";
			script: string;
			valid: boolean;
			error: string | null;
	  }
	| { type: "error"; message: string }
	| { type: "done" };

/**
 * Stream one assistant turn. `api` (not a bare fetch) so the bearer token,
 * base URL and ApiError normalisation apply — a 429 ("assistant busy", or
 * the day's free questions of a visitor used up) throws an ApiError before
 * the first event. openapi-fetch cannot type an SSE body,
 * hence `parseAs: "stream"` and the small parser below.
 */
export async function* streamScriptingChat(
	body: ScriptingChatRequest,
	signal: AbortSignal,
): AsyncGenerator<AssistantEvent> {
	const { data } = await api.POST("/api/assistant/scripting/chat", {
		body,
		signal,
		parseAs: "stream",
	});
	if (data)
		yield* readEvents<AssistantEvent>(data as ReadableStream<Uint8Array>);
}

export type StrategyChatRequest = components["schemas"]["StrategyChatRequest"];

/** A located error of the strategy engine (`validate_strategy`). */
export type StrategyScriptError = {
	line: number;
	column: number;
	message: string;
};

/** One `data:` payload of the strategy assistant's stream (issue 622; the
 * shape is api/app/assistant/strategy/schemas.py, StrategyChatEvent). */
export type StrategyEvent =
	| { type: "quota"; remaining: number }
	| { type: "delta"; text: string }
	/** The draft was rejected by the engine; a new one follows. */
	| { type: "retry"; attempt: number; errors: StrategyScriptError[] }
	/** The sentence leaves choices open, all asked at once: nothing was defaulted. */
	| { type: "question"; questions: { question: string; options: string[] }[] }
	/** Other dates, asked for by the user; null: left as it is. */
	| { type: "period"; start: string | null; end: string | null }
	| {
			type: "script";
			script: string;
			valid: boolean;
			errors: StrategyScriptError[];
			/** Written by the engine (describe_strategy), never by the model. */
			read_back: string | null;
			fingerprint: string | null;
			warm_up: string | null;
			universe: "sp500_members" | "all" | null;
			/** A script over options has an option root in place of a universe. */
			underlying: string | null;
	  }
	| { type: "error"; message: string }
	| { type: "done" };

/** One turn of the strategy assistant of the backtest page. */
export async function* streamStrategyChat(
	body: StrategyChatRequest,
	signal: AbortSignal,
): AsyncGenerator<StrategyEvent> {
	const { data } = await api.POST("/api/assistant/strategy/chat", {
		body,
		signal,
		parseAs: "stream",
	});
	if (data)
		yield* readEvents<StrategyEvent>(data as ReadableStream<Uint8Array>);
}

/** The `data:` payloads of a Server-Sent Events body. */
async function* readEvents<T>(
	stream: ReadableStream<Uint8Array>,
): AsyncGenerator<T> {
	const reader = stream.getReader();
	const decoder = new TextDecoder("utf-8");
	let buffer = "";
	try {
		for (;;) {
			const { done, value } = await reader.read();
			if (done) break;
			buffer += decoder.decode(value, { stream: true });
			// SSE events end with a blank line; a chunk may hold several or half of one.
			let cut: number;
			while ((cut = buffer.indexOf("\n\n")) !== -1) {
				const block = buffer.slice(0, cut);
				buffer = buffer.slice(cut + 2);
				const line = block.split("\n").find((l) => l.startsWith("data:"));
				if (line) yield JSON.parse(line.slice(5).trim()) as T;
			}
		}
	} finally {
		void reader.cancel().catch(() => undefined);
	}
}
