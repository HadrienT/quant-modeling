#include "quantModeling/scripting/parser.hpp"

#include "quantModeling/scripting/lexer.hpp"
#include "quantModeling/scripting/script_error.hpp"

#include "quantModeling/core/date.hpp"
#include "quantModeling/core/period.hpp"
#include "quantModeling/market/schedule.hpp"

#include <cctype>
#include <cmath>
#include <exception>
#include <memory>
#include <string>
#include <utility>

namespace quantModeling::scripting
{

    namespace
    {
        template <class N>
        ExprTree make_unary_node(ExprTree child)
        {
            auto node = std::make_unique<N>();
            node->arguments.push_back(std::move(child));
            return node;
        }

        template <class N>
        ExprTree make_binary_node(ExprTree lhs, ExprTree rhs)
        {
            auto node = std::make_unique<N>();
            node->arguments.push_back(std::move(lhs));
            node->arguments.push_back(std::move(rhs));
            return node;
        }

        bool is_condition_operator(TokenKind kind)
        {
            switch (kind)
            {
                case TokenKind::And:
                case TokenKind::Or:
                case TokenKind::Not:
                case TokenKind::Assign:
                case TokenKind::NotEqual:
                case TokenKind::Less:
                case TokenKind::LessEqual:
                case TokenKind::Greater:
                case TokenKind::GreaterEqual:
                    return true;
                default:
                    return false;
            }
        }
    } // namespace

    Parser::Parser(std::vector<Token> tokens, std::string_view source)
        : toks_(std::move(tokens)), source_(source)
    {
    }

    // ── bounds (issue #967) ──────────────────────────────────────────────────

    Parser::Nested::Nested(Parser &parser)
        : parser_(parser)
    {
        // Before the increment: a throw here runs no destructor.
        if (parser_.nesting_ >= kMaxNesting)
            parser_.fail("the script is nested too deeply (more than " + std::to_string(kMaxNesting) +
                             " levels of parentheses, calls or ifs)",
                         parser_.current());
        ++parser_.nesting_;
    }

    void Parser::count_operator(const Token &at)
    {
        if (++operators_ > kMaxOperators)
            fail("more than " + std::to_string(kMaxOperators) +
                     " operators in one statement: split it over several variables",
                 at);
    }

    namespace
    {
        std::size_t count_nodes(const Node &n)
        {
            std::size_t count = 1;
            for (const ExprTree &child : n.arguments)
                if (child)
                    count += count_nodes(*child);
            return count;
        }
    } // namespace

    // ── cursor ───────────────────────────────────────────────────────────────

    const Token &Parser::current() const
    {
        return toks_[i_];
    }

    const Token &Parser::peek(std::size_t ahead) const
    {
        const std::size_t j = i_ + ahead;
        return j < toks_.size() ? toks_[j] : toks_.back();
    }

    bool Parser::check(TokenKind kind) const
    {
        return current().kind == kind;
    }

    bool Parser::at_end() const
    {
        return current().kind == TokenKind::Eof;
    }

    const Token &Parser::advance()
    {
        const Token &tok = toks_[i_];
        if (i_ + 1 < toks_.size())
            ++i_;
        return tok;
    }

    bool Parser::match(TokenKind kind)
    {
        if (!check(kind))
            return false;
        advance();
        return true;
    }

    const Token &Parser::expect(TokenKind kind, const char *what)
    {
        if (check(kind))
            return advance();
        fail(std::string("expected ") + what + ", found " +
                 std::string(to_string(current().kind)),
             current());
    }

    void Parser::skip_newlines()
    {
        while (check(TokenKind::Newline))
            advance();
    }

    void Parser::fail(const std::string &message, const Token &at) const
    {
        throw ScriptError(message, at.line, at.col,
                          source_line_at(source_, at.line));
    }

    // ── top level ────────────────────────────────────────────────────────────

    std::vector<Event> Parser::parse()
    {
        std::vector<Event> events;
        skip_newlines();
        while (!at_end())
        {
            parse_event(events);
            skip_newlines();
        }
        if (events.empty())
            fail("empty script: expected at least one dated event", current());
        return events;
    }

    Date Parser::to_date(const Token &tok) const
    {
        try
        {
            return Date::from_iso(tok.lexeme);
        }
        catch (const std::exception &)
        {
            fail("not a valid calendar date: '" + tok.lexeme + "'", tok);
        }
    }

    namespace
    {
        std::string to_upper(const std::string &s)
        {
            std::string up;
            up.reserve(s.size());
            for (char c : s)
                up += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return up;
        }
    } // namespace

    const Calendar &Parser::resolve_calendar(const Token &tok) const
    {
        const std::string up = to_upper(tok.lexeme);
        if (up == "TARGET")
            return TARGET::instance();
        if (up == "US" || up == "UNITEDSTATES")
            return UnitedStates::instance();
        if (up == "UK" || up == "UNITEDKINGDOM")
            return UnitedKingdom::instance();
        if (up == "NONE" || up == "NULL")
            return NullCalendar::instance();
        fail("unknown calendar: '" + tok.lexeme +
                 "' (expected TARGET, US, UK, or NONE)",
             tok);
    }

    BusinessDayConvention Parser::resolve_convention(const Token &tok) const
    {
        const std::string up = to_upper(tok.lexeme);
        if (up == "F" || up == "FOLLOWING")
            return BusinessDayConvention::Following;
        if (up == "MF" || up == "MODIFIEDFOLLOWING")
            return BusinessDayConvention::ModifiedFollowing;
        if (up == "P" || up == "PRECEDING")
            return BusinessDayConvention::Preceding;
        if (up == "MP" || up == "MODIFIEDPRECEDING")
            return BusinessDayConvention::ModifiedPreceding;
        if (up == "U" || up == "UNADJUSTED")
            return BusinessDayConvention::Unadjusted;
        fail("unknown business day convention: '" + tok.lexeme +
                 "' (expected F, MF, P, MP, or U)",
             tok);
    }

    void Parser::check_asset_index(double index, const Token &tok) const
    {
        if (!(index < static_cast<double>(kMaxUnderlyings)))
            fail("asset index too large: '" + tok.lexeme + "' (a script reads at most " +
                     std::to_string(kMaxUnderlyings) + " underlyings, numbered from 0)",
                 tok);
    }

    std::vector<Date> Parser::parse_schedule()
    {
        // What the calendar refuses, said where the script says it.
        const auto located = [&](const Token &at, const auto &make)
        {
            try
            {
                return make();
            }
            catch (const InvalidInput &e)
            {
                fail(e.what(), at);
            }
        };
        expect(TokenKind::LParen, "'(' after 'schedule'");
        const Date start =
            to_date(expect(TokenKind::DateEvent, "a start date (YYYY-MM-DD)"));
        expect(TokenKind::Comma, "',' after the start date");
        const Date end =
            to_date(expect(TokenKind::DateEvent, "an end date (YYYY-MM-DD)"));
        expect(TokenKind::Comma, "',' after the end date");
        const Token &tenor_tok = expect(TokenKind::Tenor, "a tenor (e.g. 3M, 1Y)");
        const Period tenor = located(tenor_tok, [&]
                                     { return Period::parse(tenor_tok.lexeme); });
        expect(TokenKind::Comma, "',' after the tenor");
        const Calendar &calendar = resolve_calendar(
            expect(TokenKind::Identifier, "a calendar name (e.g. TARGET)"));
        expect(TokenKind::Comma, "',' after the calendar");
        const BusinessDayConvention convention = resolve_convention(expect(
            TokenKind::Identifier, "a business day convention (e.g. MF)"));
        expect(TokenKind::RParen, "')' to close 'schedule(...)'");

        const Schedule schedule = located(tenor_tok, [&]
                                          { return Schedule(start, end, tenor, calendar, convention); });
        return std::vector<Date>(schedule.begin(), schedule.end());
    }

    void Parser::parse_event(std::vector<Event> &events)
    {
        const Token &header = current();
        std::vector<Date> dates;
        if (check(TokenKind::Schedule))
        {
            const Token &keyword = advance();
            dates = parse_schedule();
            if (dates.empty())
                fail("schedule(...) produced no dates", keyword);
        }
        else
        {
            dates.push_back(to_date(expect(
                TokenKind::DateEvent,
                "an event date (YYYY-MM-DD) or 'schedule(...)'")));
            while (check(TokenKind::DateEvent))
                dates.push_back(to_date(advance()));
        }

        expect(TokenKind::Newline, "a line break after the event date");
        expect(TokenKind::Indent, "an indented statement block");

        std::vector<ExprTree> statements;
        skip_newlines();
        while (!check(TokenKind::Dedent))
        {
            if (at_end())
                fail("unexpected end of script inside an event block", current());
            statements.push_back(parse_statement());
            skip_newlines();
        }
        expect(TokenKind::Dedent, "the end of the event block");

        // Before the block is copied to each date.
        std::size_t block = 1;
        for (const ExprTree &s : statements)
            block += count_nodes(*s);
        nodes_ += block * dates.size();
        if (nodes_ > kMaxNodes)
            fail("the script is too large once its dates are expanded: this block is repeated on " +
                     std::to_string(dates.size()) + " dates",
                 header);

        for (std::size_t k = 0; k < dates.size(); ++k)
        {
            Event event;
            event.date = dates[k];
            if (k + 1 < dates.size())
            {
                event.statements.reserve(statements.size());
                for (const ExprTree &s : statements)
                    event.statements.push_back(s->clone());
            }
            else
            {
                event.statements = std::move(statements);
            }
            events.push_back(std::move(event));
        }
    }

    // ── statements ───────────────────────────────────────────────────────────

    ExprTree Parser::parse_statement()
    {
        operators_ = 0;
        ExprTree inner;
        if (check(TokenKind::If))
            inner = parse_if();
        else if (check(TokenKind::Pays))
            inner = parse_pays();
        else if (check(TokenKind::ControlPays))
        {
            advance();
            auto var = std::make_unique<NodeVar>();
            var->name = NodeControlPays::kControlVariable;
            auto node = std::make_unique<NodeControlPays>();
            node->arguments.push_back(std::move(var));
            node->arguments.push_back(parse_expr());
            inner = std::move(node);
        }
        else if (check(TokenKind::KnockOutAbove) || check(TokenKind::KnockOutBelow))
            inner = parse_knock_out();
        else if (check(TokenKind::Identifier))
            inner = parse_assignment();
        else
            fail("expected a statement: an assignment, 'pays', 'controlPays', 'knockOutAbove', "
                 "'knockOutBelow', or 'if'",
                 current());

        if (!check(TokenKind::Newline) && !check(TokenKind::Else) &&
            !check(TokenKind::EndIf) && !check(TokenKind::Dedent) && !at_end())
            fail("unexpected token after the statement", current());
        skip_newlines();

        return make_unary_node<NodeCollect>(std::move(inner));
    }

    ExprTree Parser::parse_assignment()
    {
        const Token &id = expect(TokenKind::Identifier, "a variable name");
        expect(TokenKind::Assign, "'=' in the assignment");

        auto var = std::make_unique<NodeVar>();
        var->name = id.lexeme;

        auto node = std::make_unique<NodeAssign>();
        node->arguments.push_back(std::move(var));
        node->arguments.push_back(parse_expr());
        return node;
    }

    // knockOutAbove(L) / knockOutBelow(L) (issue #369): the path is knocked
    // out if the spot reaches L (above) or falls to L (below) at this date.
    // Parsed to `#knockout = #knockout * w`, w the survival probability the
    // model computes while it draws the step into the date conditioned on
    // survival (Glasserman & Staum 2001); every payment from this date on is
    // multiplied by the weight (visitors/knock_outs.hpp). L is any
    // expression known today: ScriptedProduct resolves it. An optional
    // second argument, knockOutAbove(L, R), is a rebate R paid at the date
    // if the path is knocked out there (issue #370).
    ExprTree Parser::parse_knock_out()
    {
        const Token &tok = current();
        const bool above = tok.kind == TokenKind::KnockOutAbove;
        const char *name = above ? "knockOutAbove" : "knockOutBelow";
        advance();
        expect(TokenKind::LParen, (std::string("'(' after '") + name + "'").c_str());
        auto weight = std::make_unique<NodeStepQuantity>();
        weight->kind = StepQuantity::KnockOut;
        weight->above = above;
        weight->arguments.push_back(parse_expr());
        // knockOutAbove(L, rebate) (issue #370): the rebate is paid at the
        // date where the path is knocked out (prepare_knock_outs).
        if (check(TokenKind::Comma))
        {
            advance();
            weight->arguments.push_back(parse_expr());
        }
        expect(TokenKind::RParen, (std::string("')' to close '") + name + "(...)'").c_str());

        auto target = std::make_unique<NodeVar>();
        target->name = NodeStepQuantity::kKnockOutVariable;
        auto read = std::make_unique<NodeVar>();
        read->name = NodeStepQuantity::kKnockOutVariable;
        auto product = std::make_unique<NodeMult>();
        product->arguments.push_back(std::move(read));
        product->arguments.push_back(std::move(weight));
        auto node = std::make_unique<NodeAssign>();
        node->arguments.push_back(std::move(target));
        node->arguments.push_back(std::move(product));
        return node;
    }

    ExprTree Parser::parse_pays()
    {
        expect(TokenKind::Pays, "'pays'");
        return make_unary_node<NodePays>(parse_expr());
    }

    ExprTree Parser::parse_if()
    {
        const Nested nested(*this);
        expect(TokenKind::If, "'if'");

        auto node = std::make_unique<NodeIf>();
        node->arguments.push_back(parse_condition());
        expect(TokenKind::Then, "'then' after the condition");
        skip_newlines();

        while (!check(TokenKind::Else) && !check(TokenKind::EndIf))
        {
            if (at_end() || check(TokenKind::Dedent))
                fail("unterminated 'if': expected 'else' or 'endIf'", current());
            node->arguments.push_back(parse_statement());
        }
        node->firstElse = node->arguments.size();

        if (match(TokenKind::Else))
        {
            skip_newlines();
            while (!check(TokenKind::EndIf))
            {
                if (at_end() || check(TokenKind::Dedent))
                    fail("unterminated 'if': expected 'endIf'", current());
                node->arguments.push_back(parse_statement());
            }
        }
        expect(TokenKind::EndIf, "'endIf' to close the 'if'");
        return node;
    }

    // ── conditions ───────────────────────────────────────────────────────────

    ExprTree Parser::parse_condition()
    {
        return parse_cond_or();
    }

    ExprTree Parser::parse_cond_or()
    {
        ExprTree left = parse_cond_and();
        while (check(TokenKind::Or))
        {
            count_operator(advance());
            left = make_binary_node<NodeOr>(std::move(left), parse_cond_and());
        }
        return left;
    }

    ExprTree Parser::parse_cond_and()
    {
        ExprTree left = parse_cond_elem();
        while (check(TokenKind::And))
        {
            count_operator(advance());
            left = make_binary_node<NodeAnd>(std::move(left), parse_cond_elem());
        }
        return left;
    }

    bool Parser::lparen_starts_condition() const
    {
        int depth = 0;
        for (std::size_t j = i_; j < toks_.size(); ++j)
        {
            const TokenKind kind = toks_[j].kind;
            if (kind == TokenKind::LParen)
            {
                ++depth;
            }
            else if (kind == TokenKind::RParen)
            {
                --depth;
                if (depth == 0)
                    return false;
            }
            else if (kind == TokenKind::Newline || kind == TokenKind::Eof ||
                     kind == TokenKind::Then)
            {
                return false;
            }
            else if (depth == 1 && is_condition_operator(kind))
            {
                return true;
            }
        }
        return false;
    }

    ExprTree Parser::parse_cond_elem()
    {
        const Nested nested(*this);
        if (match(TokenKind::Not))
            return make_unary_node<NodeNot>(parse_cond_elem());

        if (check(TokenKind::Exercise) || check(TokenKind::Call))
        {
            // A condition in its own right: `if exercise(spot()) then`.
            auto node = std::make_unique<NodeExercise>();
            node->issuer = advance().kind == TokenKind::Call;
            expect(TokenKind::LParen, node->issuer ? "'(' after 'call'" : "'(' after 'exercise'");
            if (!check(TokenKind::RParen))
            {
                node->arguments.push_back(parse_expr());
                while (match(TokenKind::Comma))
                    node->arguments.push_back(parse_expr());
            }
            expect(TokenKind::RParen, "')' to close the regressors");
            return node;
        }

        if (check(TokenKind::LParen) && lparen_starts_condition())
        {
            advance(); // '('
            ExprTree inner = parse_cond_or();
            expect(TokenKind::RParen, "')' to close the parenthesised condition");
            return inner;
        }
        return parse_comparison();
    }

    ExprTree Parser::parse_comparison()
    {
        ExprTree lhs = parse_expr();
        const TokenKind kind = current().kind;

        ExprTree node;
        switch (kind)
        {
            case TokenKind::Assign:
                node = std::make_unique<NodeEqual>();
                break;
            case TokenKind::NotEqual:
                node = std::make_unique<NodeNotEqual>();
                break;
            case TokenKind::Less:
                node = std::make_unique<NodeInferior>();
                break;
            case TokenKind::LessEqual:
                node = std::make_unique<NodeInfEqual>();
                break;
            case TokenKind::Greater:
                node = std::make_unique<NodeSuperior>();
                break;
            case TokenKind::GreaterEqual:
                node = std::make_unique<NodeSupEqual>();
                break;
            default:
                fail("expected a comparison operator (=, !=, <, <=, >, >=)",
                     current());
        }
        advance();
        node->arguments.push_back(std::move(lhs));
        node->arguments.push_back(parse_expr());
        return node;
    }

    // ── expressions ──────────────────────────────────────────────────────────

    ExprTree Parser::parse_expr()
    {
        const Nested nested(*this);
        ExprTree left = parse_term();
        while (check(TokenKind::Plus) || check(TokenKind::Minus))
        {
            const bool plus = check(TokenKind::Plus);
            count_operator(advance());
            ExprTree right = parse_term();
            left = plus ? make_binary_node<NodeAdd>(std::move(left),
                                                    std::move(right))
                        : make_binary_node<NodeSub>(std::move(left),
                                                    std::move(right));
        }
        return left;
    }

    ExprTree Parser::parse_term()
    {
        ExprTree left = parse_factor();
        while (check(TokenKind::Star) || check(TokenKind::Slash))
        {
            const bool star = check(TokenKind::Star);
            count_operator(advance());
            ExprTree right = parse_factor();
            left = star ? make_binary_node<NodeMult>(std::move(left),
                                                     std::move(right))
                        : make_binary_node<NodeDiv>(std::move(left),
                                                    std::move(right));
        }
        return left;
    }

    ExprTree Parser::parse_factor()
    {
        ExprTree base = parse_unary();
        if (!check(TokenKind::Caret))
            return base;
        const Nested nested(*this);
        advance();
        return make_binary_node<NodePow>(std::move(base), parse_factor());
    }

    ExprTree Parser::parse_unary()
    {
        if (match(TokenKind::Minus))
            return make_unary_node<NodeUminus>(parse_atom());
        if (match(TokenKind::Plus))
            return make_unary_node<NodeUplus>(parse_atom());
        return parse_atom();
    }

    ExprTree Parser::parse_call(TokenKind function)
    {
        advance(); // the function name
        expect(TokenKind::LParen, "'(' after the function name");

        std::vector<ExprTree> args;
        if (!check(TokenKind::RParen))
        {
            args.push_back(parse_expr());
            while (match(TokenKind::Comma))
                args.push_back(parse_expr());
        }
        const Token &close =
            expect(TokenKind::RParen, "')' to close the argument list");

        const std::size_t n = args.size();
        ExprTree node;
        switch (function)
        {
            case TokenKind::Min:
                node = std::make_unique<NodeMin>();
                if (n != 2)
                    fail("min() takes exactly two arguments", close);
                break;
            case TokenKind::Max:
                node = std::make_unique<NodeMax>();
                if (n != 2)
                    fail("max() takes exactly two arguments", close);
                break;
            case TokenKind::Smooth:
                node = std::make_unique<NodeSmooth>();
                if (n != 2)
                    fail("smooth() takes exactly two arguments (value, half-width)",
                         close);
                break;
            case TokenKind::Log:
                node = std::make_unique<NodeLog>();
                if (n != 1)
                    fail("log() takes exactly one argument", close);
                break;
            case TokenKind::Exp:
                node = std::make_unique<NodeExp>();
                if (n != 1)
                    fail("exp() takes exactly one argument", close);
                break;
            case TokenKind::Sqrt:
                node = std::make_unique<NodeSqrt>();
                if (n != 1)
                    fail("sqrt() takes exactly one argument", close);
                break;
            case TokenKind::Abs:
                node = std::make_unique<NodeAbs>();
                if (n != 1)
                    fail("abs() takes exactly one argument", close);
                break;
            default:
                fail("unknown function", close);
        }
        node->arguments = std::move(args);
        return node;
    }

    ExprTree Parser::parse_atom()
    {
        const Token &tok = current();
        switch (tok.kind)
        {
            case TokenKind::Number:
            {
                advance();
                auto node = std::make_unique<NodeConst>();
                try
                {
                    node->value = std::stod(tok.lexeme);
                }
                catch (const std::exception &)
                {
                    fail("number out of range: '" + tok.lexeme + "'", tok);
                }
                return node;
            }
            case TokenKind::Identifier:
            {
                advance();
                auto node = std::make_unique<NodeVar>();
                node->name = tok.lexeme;
                return node;
            }
            case TokenKind::Spot:
            {
                advance();
                expect(TokenKind::LParen, "'(' after 'spot'");
                auto node = std::make_unique<NodeSpot>();
                if (!check(TokenKind::RParen))
                {
                    const Token &idx = expect(
                        TokenKind::Number,
                        "an asset index (a non-negative integer) or ')'");
                    double value = 0.0;
                    try
                    {
                        value = std::stod(idx.lexeme);
                    }
                    catch (const std::exception &)
                    {
                        fail("invalid asset index: '" + idx.lexeme + "'", idx);
                    }
                    if (value < 0.0 || value != std::floor(value))
                        fail("spot(i): i must be a non-negative integer", idx);
                    check_asset_index(value, idx);
                    node->index = static_cast<std::size_t>(value);
                }
                expect(TokenKind::RParen, "')' to close 'spot(...)'");
                return node;
            }
            case TokenKind::Df:
            {
                advance();
                expect(TokenKind::LParen, "'(' after 'df'");
                const Token &date_tok =
                    expect(TokenKind::DateEvent, "a calendar date (YYYY-MM-DD)");
                auto node = std::make_unique<NodeDf>();
                node->date = to_date(date_tok);
                expect(TokenKind::RParen, "')' to close 'df(...)'");
                return node;
            }
            case TokenKind::Fwd:
            {
                advance();
                expect(TokenKind::LParen, "'(' after 'fwd'");
                const Token &date_tok = expect(TokenKind::DateEvent, "a calendar date (YYYY-MM-DD)");
                auto node = std::make_unique<NodeFwd>();
                node->date = to_date(date_tok);
                expect(TokenKind::RParen, "')' to close 'fwd(...)'");
                return node;
            }
            case TokenKind::Vol:
            {
                advance();
                expect(TokenKind::LParen, "'(' after 'vol'");
                expect(TokenKind::RParen, "')' -- vol() takes no argument: the volatility of spot() at the date");
                return std::make_unique<NodeVol>();
            }
            case TokenKind::Yf:
            case TokenKind::FwdRate:
            {
                const bool rate = tok.kind == TokenKind::FwdRate;
                advance();
                expect(TokenKind::LParen, rate ? "'(' after 'fwdRate'" : "'(' after 'yf'");
                const Token &from_tok = expect(TokenKind::DateEvent, "a calendar date (YYYY-MM-DD)");
                expect(TokenKind::Comma, "',' between the two dates");
                const Token &to_tok = expect(TokenKind::DateEvent, "a calendar date (YYYY-MM-DD)");
                const Token &close = expect(TokenKind::RParen, rate ? "')' to close 'fwdRate(...)'"
                                                                    : "')' to close 'yf(...)'");
                const Date from = to_date(from_tok), to = to_date(to_tok);
                if (!(from < to))
                    fail(std::string(rate ? "fwdRate" : "yf") + "(START, END): START must be before END", close);
                auto yf = std::make_unique<NodeYf>();
                yf->from = from;
                yf->to = to;
                if (!rate)
                    return yf;
                // fwdRate(S, E) = (df(S) / df(E) - 1) / yf(S, E): the simple
                // rate the curve implies over [S, E], seen at the event --
                // written with df() and yf(), so every evaluator, the bytecode,
                // the IR and the adjoints already have it.
                auto df_from = std::make_unique<NodeDf>();
                df_from->date = from;
                auto df_to = std::make_unique<NodeDf>();
                df_to->date = to;
                auto ratio = std::make_unique<NodeDiv>();
                ratio->arguments.push_back(std::move(df_from));
                ratio->arguments.push_back(std::move(df_to));
                auto one = std::make_unique<NodeConst>();
                one->value = 1.0;
                auto growth = std::make_unique<NodeSub>();
                growth->arguments.push_back(std::move(ratio));
                growth->arguments.push_back(std::move(one));
                auto out = std::make_unique<NodeDiv>();
                out->arguments.push_back(std::move(growth));
                out->arguments.push_back(std::move(yf));
                return out;
            }
            case TokenKind::SurvivalAbove:
            case TokenKind::SurvivalBelow:
            case TokenKind::LastStepCall:
            case TokenKind::LastStepPut:
            case TokenKind::LastStepDigital:
            {
                auto node = std::make_unique<NodeStepQuantity>();
                const char *name = "survivalAbove";
                const char *what = "a barrier level (a positive number)";
                switch (tok.kind)
                {
                    case TokenKind::SurvivalBelow:
                        node->above = false;
                        name = "survivalBelow";
                        break;
                    case TokenKind::LastStepCall:
                        node->kind = StepQuantity::LastStepCall;
                        name = "lastStepCall";
                        break;
                    case TokenKind::LastStepPut:
                        node->kind = StepQuantity::LastStepPut;
                        name = "lastStepPut";
                        break;
                    case TokenKind::LastStepDigital:
                        node->kind = StepQuantity::LastStepDigital;
                        name = "lastStepDigital";
                        break;
                    default:
                        break;
                }
                const bool barrier = node->kind == StepQuantity::Survival;
                if (!barrier)
                    what = "a strike (a positive number)";
                const char *letter = barrier ? "L" : "K";
                advance();
                const std::string open = std::string("'(' after '") + name + "'";
                expect(TokenKind::LParen, open.c_str());
                // A barrier level is a literal: the model needs it before the
                // simulation, as df() needs its date. So is a strike written
                // as a number -- the model then computes the expectation --
                // but a strike may also be an expression (`strike * s0`,
                // issue #363): the model then hands over the step's forward
                // and variance, and the payoff applies Black's formula.
                const bool literal = barrier || (check(TokenKind::Number) && (peek(1).kind == TokenKind::RParen ||
                                                                              peek(1).kind == TokenKind::Comma));
                if (!literal)
                    node->arguments.push_back(parse_expr());
                else
                {
                    const Token &level = expect(TokenKind::Number, what);
                    try
                    {
                        node->level = std::stod(level.lexeme);
                    }
                    catch (const std::exception &)
                    {
                        fail(std::string("invalid ") + (barrier ? "barrier level" : "strike") + ": '" + level.lexeme +
                                 "'",
                             level);
                    }
                    if (!(node->level > 0.0))
                        fail(std::string(name) + "(" + letter + "): " + letter + " must be a positive number", level);
                }
                if (check(TokenKind::Comma))
                {
                    advance();
                    const Token &idx = expect(TokenKind::Number, "an asset index (a non-negative integer)");
                    double value = 0.0;
                    try
                    {
                        value = std::stod(idx.lexeme);
                    }
                    catch (const std::exception &)
                    {
                        fail("invalid asset index: '" + idx.lexeme + "'", idx);
                    }
                    if (value < 0.0 || value != std::floor(value))
                        fail(std::string(name) + "(" + letter + ", i): i must be a non-negative integer", idx);
                    check_asset_index(value, idx);
                    node->asset = static_cast<std::size_t>(value);
                }
                const std::string close = std::string("')' to close '") + name + "(...)'";
                expect(TokenKind::RParen, close.c_str());
                return node;
            }
            case TokenKind::Min:
            case TokenKind::Max:
            case TokenKind::Log:
            case TokenKind::Exp:
            case TokenKind::Sqrt:
            case TokenKind::Abs:
            case TokenKind::Smooth:
                return parse_call(tok.kind);
            case TokenKind::LParen:
            {
                advance();
                ExprTree inner = parse_expr();
                expect(TokenKind::RParen, "')' to close the expression");
                return inner;
            }
            default:
                fail("expected a number, a variable, a function call, or '('", tok);
        }
    }

    // ── free function ────────────────────────────────────────────────────────

    std::vector<Event> parse_script(const std::string &source)
    {
        if (source.size() > Parser::kMaxSourceLength)
            throw InvalidInput("the script has " + std::to_string(source.size()) + " characters, over the " +
                               std::to_string(Parser::kMaxSourceLength) + " it may have");
        Lexer lexer(source);
        std::vector<Token> tokens = lexer.tokenize();
        Parser parser(std::move(tokens), source);
        return parser.parse();
    }

} // namespace quantModeling::scripting
