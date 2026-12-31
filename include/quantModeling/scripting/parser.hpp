#ifndef QM_SCRIPTING_PARSER_HPP
#define QM_SCRIPTING_PARSER_HPP

#include "quantModeling/core/date.hpp"
#include "quantModeling/market/calendars.hpp"
#include "quantModeling/market/conventions.hpp"
#include "quantModeling/scripting/event.hpp"
#include "quantModeling/scripting/node.hpp"
#include "quantModeling/scripting/token.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace quantModeling::scripting
{

    /**
     * @brief Token stream -> AST, recursive descent, hand-written (ADR-S1).
     *
     * One method per grammar level (blueprint/wp/16-scripting.md §1.2):
     * parse_expr -> parse_term -> parse_factor -> parse_unary -> parse_atom for
     * the arithmetic ladder, parse_cond_or -> parse_cond_and -> parse_cond_elem
     * -> parse_comparison for conditions. `^` is right-associative through the
     * recursion in parse_factor.
     *
     * Each parsed statement is wrapped in a NodeCollect. A shared date line
     * yields one Event per date, each with an independent deep copy of the
     * block.
     *
     * Malformed input throws ScriptError with the offending token's
     * line / column and a pointed extract of the source.
     */
    class Parser
    {
      public:
        // What a script may hold (issue #967). Every pass over the tree is
        // recursive, down to its destructor, so an unbounded depth overflows
        // the call stack, which ends the process, not the request; and one
        // line, `schedule(..., 9999-12-31, 1D, ...)`, repeats a block two
        // million times. The bounds are far above any product: the
        // library's longest script has 2,700 characters.
        static constexpr std::size_t kMaxSourceLength = 100'000;
        static constexpr std::size_t kMaxNesting = 200;
        /// `a + b + c + ...` is a tree as deep as it has operators.
        static constexpr std::size_t kMaxOperators = 2'000;
        /// Nodes over all the dates. Thirty years of daily observations
        /// leave 120 per date.
        static constexpr std::size_t kMaxNodes = 1'000'000;
        /// Underlyings: spot(i) sizes every table by its largest i.
        static constexpr std::size_t kMaxUnderlyings = 256;

        Parser(std::vector<Token> tokens, std::string_view source);

        std::vector<Event> parse();

      private:
        const Token &peek(std::size_t ahead = 0) const;
        const Token &current() const;
        bool check(TokenKind kind) const;
        bool match(TokenKind kind);
        const Token &expect(TokenKind kind, const char *what);
        const Token &advance();
        bool at_end() const;
        void skip_newlines();
        [[noreturn]] void fail(const std::string &message,
                               const Token &at) const;
        Date to_date(const Token &tok) const;
        std::vector<Date> parse_schedule();
        /// Fails at `tok` on an index of kMaxUnderlyings or more.
        void check_asset_index(double index, const Token &tok) const;
        const Calendar &resolve_calendar(const Token &tok) const;
        BusinessDayConvention resolve_convention(const Token &tok) const;

        void parse_event(std::vector<Event> &events);
        ExprTree parse_statement();
        ExprTree parse_assignment();
        ExprTree parse_pays();
        ExprTree parse_knock_out();
        ExprTree parse_if();

        ExprTree parse_condition();
        ExprTree parse_cond_or();
        ExprTree parse_cond_and();
        ExprTree parse_cond_elem();
        ExprTree parse_comparison();
        bool lparen_starts_condition() const;

        ExprTree parse_expr();
        ExprTree parse_term();
        ExprTree parse_factor();
        ExprTree parse_unary();
        ExprTree parse_atom();
        ExprTree parse_call(TokenKind function);

        /// One more level of parentheses, calls, `^`, `not` or `if` for as
        /// long as it lives.
        class Nested
        {
          public:
            explicit Nested(Parser &parser);
            ~Nested() { --parser_.nesting_; }
            Nested(const Nested &) = delete;
            Nested &operator=(const Nested &) = delete;

          private:
            Parser &parser_;
        };
        /// One more binary operator in the statement being read.
        void count_operator(const Token &at);

        std::vector<Token> toks_;
        std::string source_;
        std::size_t i_ = 0;
        std::size_t nesting_ = 0;
        std::size_t operators_ = 0; ///< of the current statement
        std::size_t nodes_ = 0;     ///< of the events parsed so far
    };

    /// Convenience: lex then parse `source` in one call.
    std::vector<Event> parse_script(const std::string &source);

} // namespace quantModeling::scripting

#endif // QM_SCRIPTING_PARSER_HPP
