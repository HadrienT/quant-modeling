#ifndef QM_SCRIPTING_TOKEN_HPP
#define QM_SCRIPTING_TOKEN_HPP

#include <cstddef>
#include <string>
#include <string_view>

namespace quantModeling::scripting
{

    /// One lexical unit of a payoff script.
    ///
    /// The lexer turns source text into a flat stream of these; the parser
    /// (recursive descent, one function per grammar level) consumes it. Layout
    /// is explicit: Newline ends a logical line, Indent / Dedent bracket the
    /// statement block of an event. See blueprint/wp/16-scripting.md §1.2 for
    /// the grammar and §3 for the hand-written lexer / parser (ADR-S1).
    enum class TokenKind
    {
        // ── literals ──────────────────────────────────────────────────────
        Number,     ///< integer or decimal, e.g. 1000, 0.70, 1.02
        Identifier, ///< a script variable, e.g. spot0, ki, period
        DateEvent,  ///< an ISO-8601 calendar date, e.g. 2025-06-16
        Tenor,      ///< a schedule() tenor, e.g. 3M, 1Y, 2W, 10D

        // ── keywords (case-insensitive) ───────────────────────────────────
        If,
        Then,
        Else,
        EndIf,
        Pays,
        And,
        Or,
        Not,

        // ── built-in functions ────────────────────────────────────────────
        Min,
        Max,
        Log,
        Exp,
        Sqrt,
        Abs,
        Smooth,
        Spot,
        Df,              ///< df(DATE) -- future discount factor lookup (WP 16e)
        Fwd,             ///< fwd(DATE) -- forward of the underlying for DATE, seen at the event (dividends)
        Vol,             ///< vol() -- instantaneous volatility of spot() at the event; `vol` alone is a name
        Yf,              ///< yf(DATE, DATE) -- year fraction between two dates, the script's day count
        FwdRate,         ///< fwdRate(DATE, DATE) -- simple forward rate, (df(S) / df(E) - 1) / yf(S, E)
        SurvivalAbove,   ///< survivalAbove(L[, i]) -- bridge survival above L since the last event (WP 26 P2)
        SurvivalBelow,   ///< survivalBelow(L[, i]) -- bridge survival below L since the last event (WP 26 P2)
        LastStepCall,    ///< lastStepCall(K[, i]) -- E[max(S - K, 0)] over the model's last step (WP 27 §8 rung 1)
        LastStepPut,     ///< lastStepPut(K[, i]) -- E[max(K - S, 0)] over the model's last step (WP 27 §8 rung 1)
        LastStepDigital, ///< lastStepDigital(K[, i]) -- P(S > K) over the model's last step (WP 27 §8 rung 1)
        KnockOutAbove,   ///< knockOutAbove(L) -- a statement: the path dies if the spot reaches L at this date (#369)
        KnockOutBelow,   ///< knockOutBelow(L) -- a statement: the path dies if the spot falls to L at this date (#369)
        ControlPays,     ///< controlPays expr -- a cash flow of the script's analytic control (WP 26 P2)
        Schedule,        ///< schedule(start, end, tenor, calendar, convention) -- WP 16e
        Exercise,        ///< exercise(regressors...) -- the holder's early exercise (LSMC)
        Call,            ///< call(regressors...) -- the issuer's call (LSMC)

        // ── operators and punctuation ─────────────────────────────────────
        Plus,
        Minus,
        Star,
        Slash,
        Caret,        ///< ^ , right-associative
        Assign,       ///< = ; assignment at statement head, equality in a condition
        NotEqual,     ///< !=
        Less,         ///< <
        LessEqual,    ///< <=
        Greater,      ///< >
        GreaterEqual, ///< >=
        LParen,
        RParen,
        Comma,

        // ── layout ────────────────────────────────────────────────────────
        Newline,
        Indent,
        Dedent,
        Eof
    };

    /// Human-readable spelling of a kind, for error messages and the Debugger.
    std::string_view to_string(TokenKind kind);

    struct Token
    {
        TokenKind kind = TokenKind::Eof;
        std::string lexeme;   ///< exact source text ("" for layout tokens)
        std::size_t line = 1; ///< 1-based line of the first character
        std::size_t col = 1;  ///< 1-based column of the first character
    };

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_TOKEN_HPP
