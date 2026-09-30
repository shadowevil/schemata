#include "sql/check_expr.h"

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sql/tokens.h"

namespace schemata::detail {
namespace {

/// A literal's text in quotes, a quote inside it doubled, so that no two
/// literals -- nor a literal and what follows it -- spell the same.
[[nodiscard]] std::string quoted(std::string_view text) {
    std::string out;
    out += '\'';
    for (const char c : text) {
        out += c;
        if (c == '\'') {
            out += '\'';
        }
    }
    out += '\'';
    return out;
}

/// One token, as the canonical form spells it.
///
/// A quoted identifier and a bare one land in the same place, which is the
/// point: `"level"`, `` `level` `` and `level` are one column on every engine
/// here, and only the quotes say otherwise. A string literal keeps its case,
/// because a string literal is data.
[[nodiscard]] std::string spell(const SqlToken& token) {
    switch (token.kind) {
    case SqlToken::Kind::string:
        return quoted(token.text);
    case SqlToken::Kind::blob:
        return "X" + quoted(upper(token.text));
    case SqlToken::Kind::number:
        return token.text;
    case SqlToken::Kind::word:
    case SqlToken::Kind::identifier:
        return upper(token.text);
    case SqlToken::Kind::symbol:
        break;
    }
    // The spellings that mean the same thing. SQLite takes `==` and every
    // engine here takes `!=`, and a server hands back the other one.
    if (token.text == "==") {
        return "=";
    }
    if (token.text == "!=") {
        return "<>";
    }
    return token.text;
}

/// Whether this word before a string literal is `_binary`, the one
/// introducer that changes what the literal is.
[[nodiscard]] bool binary_introducer(const SqlToken& token) {
    return token.kind == SqlToken::Kind::word && upper(token.text) == "_BINARY";
}

/// Drop MySQL's charset introducers.
///
/// `CHECK (status IN ('a'))` comes back out of MySQL as
/// `` (`status` in (_utf8mb4'a')) ``. The introducer says which charset the
/// literal is in, which is a property of the server rather than of the rule,
/// and it is never in what the model wrote.
///
/// All but `_binary`, which makes the literal a byte string and the
/// comparison a byte comparison: `x <> _binary'a'` is another rule than
/// `x <> 'a'` on a case-insensitive column. Both servers keep it as written,
/// so the model's and the server's arrive at one spelling with it kept.
[[nodiscard]] std::vector<SqlToken> without_introducers(std::vector<SqlToken> tokens) {
    std::vector<SqlToken> out;
    out.reserve(tokens.size());
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        const bool introducer = tokens[i].kind == SqlToken::Kind::word &&
                                tokens[i].text.size() > 1 && tokens[i].text.front() == '_' &&
                                !binary_introducer(tokens[i]) && i + 1 < tokens.size() &&
                                tokens[i + 1].kind == SqlToken::Kind::string;
        if (!introducer) {
            out.push_back(std::move(tokens[i]));
        }
    }
    return out;
}

/// Every token in order, separated by one space.
///
/// What an expression the parser could not take falls back to.
[[nodiscard]] std::string flat(const std::vector<SqlToken>& tokens) {
    std::string out;
    for (const auto& token : tokens) {
        if (!out.empty()) {
            out += ' ';
        }
        out += spell(token);
    }
    return out;
}

[[nodiscard]] bool is_comparison(std::string_view op) noexcept {
    return op == "=" || op == "<>" || op == "<" || op == "<=" || op == ">" || op == ">=";
}

/// Enough of SQL's expression grammar to re-parenthesise a CHECK.
///
/// Precedence climbing, one function per level, lowest first. It parses to a
/// string rather than to a tree because nothing here wants a tree: the only
/// question ever asked of a CHECK is whether two of them are the same rule,
/// and a canonical string answers that.
///
/// `||` sits at the concatenation level, which is what SQLite means by it and
/// not what stock MySQL does (there it is OR). Both sides of every comparison
/// go through this same parser, so the choice is at least consistent; a model
/// that writes `||` and means OR is not portable in the first place.
class Parser {
public:
    explicit Parser(const std::vector<SqlToken>& tokens) noexcept : tokens_(tokens) {}

    /// The canonical form, or nothing when this is not an expression it knows.
    [[nodiscard]] std::optional<std::string> run() {
        auto out = expression();
        if (!ok_ || !out || at_ != tokens_.size()) {
            return std::nullopt;
        }
        return out;
    }
    /// What a canonical form this parser produced is a conjunction of.
    ///
    /// Looked up by the text rather than carried beside it, because a grouped
    /// expression hands its inner text straight back out -- so `(a AND b)` and
    /// `a AND b` arrive here as the same string, which is the point.
    [[nodiscard]] std::vector<std::string> terms_of(const std::string& text) const {
        const auto found = conjunctions_.find(text);
        return found == conjunctions_.end() ? std::vector<std::string>{text} : found->second;
    }

private:
    using Rule = std::optional<std::string> (Parser::*)();

    const std::vector<SqlToken>& tokens_;
    std::size_t                  at_ = 0;
    bool                         ok_ = true;

    /// Every AND this parser built, by its canonical text, with the terms
    /// it joins -- flattened, so a chain of three is three terms.
    std::map<std::string, std::vector<std::string>> conjunctions_;

    [[nodiscard]] bool done() const noexcept { return at_ >= tokens_.size(); }

    [[nodiscard]] bool word(std::string_view keyword) const {
        return !done() && is_keyword(tokens_[at_], keyword);
    }

    [[nodiscard]] bool symbol(std::string_view text) const {
        return !done() && is_symbol(tokens_[at_], text);
    }

    bool take_word(std::string_view keyword) {
        const bool hit = word(keyword);
        at_ += hit ? 1 : 0;
        return hit;
    }

    bool take_symbol(std::string_view text) {
        const bool hit = symbol(text);
        at_ += hit ? 1 : 0;
        return hit;
    }

    /// Give up. Everything above unwinds and `normalise_check` falls back.
    std::optional<std::string> give_up() {
        ok_ = false;
        return std::nullopt;
    }

    [[nodiscard]] static std::string joined(std::string_view left, std::string_view op,
                                            std::string_view right) {
        std::string out = "(";
        out += left;
        out += ' ';
        out += op;
        out += ' ';
        out += right;
        out += ')';
        return out;
    }

    /// One left-associative level: `next`, separated by any of `operators`.
    std::optional<std::string> binary(Rule next, std::vector<std::string_view> operators,
                                      bool keywords) {
        auto left = (this->*next)();
        if (!left) {
            return std::nullopt;
        }
        for (;;) {
            std::string_view found;
            for (const auto op : operators) {
                if (keywords ? word(op) : symbol(op)) {
                    found = op;
                    break;
                }
            }
            if (found.empty()) {
                return left;
            }
            ++at_;
            auto right = (this->*next)();
            if (!right) {
                return std::nullopt;
            }
            if (found == "AND") {
                auto terms = terms_of(*left);
                for (auto& term : terms_of(*right)) {
                    terms.push_back(std::move(term));
                }
                left                = joined(*left, found, *right);
                conjunctions_[*left] = std::move(terms);
                continue;
            }
            left = joined(*left, found, *right);
        }
    }

    std::optional<std::string> expression() { return binary(&Parser::exclusive_or, {"OR"}, true); }

    std::optional<std::string> exclusive_or() {
        return binary(&Parser::conjunction, {"XOR"}, true);
    }

    std::optional<std::string> conjunction() { return binary(&Parser::negation, {"AND"}, true); }

    std::optional<std::string> negation() {
        if (take_word("NOT")) {
            auto operand = negation();
            if (!operand) {
                return std::nullopt;
            }
            return "(NOT " + *operand + ")";
        }
        return comparison();
    }

    /// `IS`, `IN`, `BETWEEN`, `LIKE` and the six operators, each of the last
    /// four able to carry a NOT in front of it.
    std::optional<std::string> comparison() {
        auto left = bitwise_or();
        if (!left) {
            return std::nullopt;
        }

        for (;;) {
            if (!done() && tokens_[at_].kind == SqlToken::Kind::symbol &&
                is_comparison(spell(tokens_[at_]))) {
                const std::string op = spell(tokens_[at_++]);
                auto              right = bitwise_or();
                if (!right) {
                    return std::nullopt;
                }
                left = joined(*left, op, *right);
                continue;
            }

            if (take_word("IS")) {
                const bool negated = take_word("NOT");
                auto       right   = bitwise_or();
                if (!right) {
                    return std::nullopt;
                }
                left = joined(*left, negated ? "IS NOT" : "IS", *right);
                continue;
            }

            // A NOT here belongs to the operator after it, if there is one.
            const std::size_t before  = at_;
            const bool        negated = take_word("NOT");

            if (take_word("IN")) {
                auto list = value_list();
                if (!list) {
                    return std::nullopt;
                }
                left = joined(*left, negated ? "NOT IN" : "IN", *list);
                continue;
            }

            if (take_word("BETWEEN")) {
                auto low = bitwise_or();
                if (!low) {
                    return std::nullopt;
                }
                if (!take_word("AND")) {
                    return give_up();
                }
                auto high = bitwise_or();
                if (!high) {
                    return std::nullopt;
                }
                std::string out = "(";
                out += *left;
                out += negated ? " NOT BETWEEN " : " BETWEEN ";
                out += *low;
                out += " AND ";
                out += *high;
                out += ')';
                left = out;
                continue;
            }

            static constexpr std::string_view matchers[] = {"LIKE", "GLOB", "REGEXP", "MATCH"};
            std::string_view                  matcher;
            for (const auto candidate : matchers) {
                if (word(candidate)) {
                    matcher = candidate;
                    break;
                }
            }
            if (!matcher.empty()) {
                ++at_;
                auto right = bitwise_or();
                if (!right) {
                    return std::nullopt;
                }
                std::string op = negated ? "NOT " : "";
                op += matcher;
                left = joined(*left, op, *right);
                continue;
            }

            at_ = before;
            return left;
        }
    }

    std::optional<std::string> bitwise_or() { return binary(&Parser::bitwise_and, {"|"}, false); }

    std::optional<std::string> bitwise_and() { return binary(&Parser::shift, {"&"}, false); }

    std::optional<std::string> shift() {
        return binary(&Parser::additive, {"<<", ">>"}, false);
    }

    std::optional<std::string> additive() {
        return binary(&Parser::multiplicative, {"+", "-", "||"}, false);
    }

    std::optional<std::string> multiplicative() {
        return binary(&Parser::unary, {"*", "/", "%"}, false);
    }

    std::optional<std::string> unary() {
        static constexpr std::string_view prefixes[] = {"-", "+", "~"};
        for (const auto op : prefixes) {
            if (take_symbol(op)) {
                auto operand = unary();
                if (!operand) {
                    return std::nullopt;
                }
                std::string out = "(";
                out += op;
                out += *operand;
                out += ')';
                return out;
            }
        }
        return collated();
    }

    std::optional<std::string> collated() {
        auto operand = primary();
        if (!operand) {
            return std::nullopt;
        }
        while (take_word("COLLATE")) {
            if (done() || tokens_[at_].kind == SqlToken::Kind::symbol) {
                return give_up();
            }
            std::string out = "(";
            out += *operand;
            out += " COLLATE ";
            out += spell(tokens_[at_++]);
            out += ')';
            operand = out;
        }
        return operand;
    }

    /// `(a, b, c)` after IN, kept parenthesised because it is a list rather
    /// than a grouped expression.
    std::optional<std::string> value_list() {
        if (!take_symbol("(")) {
            return give_up();
        }
        std::string out = "(";
        for (bool first = true;; first = false) {
            if (!first && !take_symbol(",")) {
                break;
            }
            auto item = expression();
            if (!item) {
                return std::nullopt;
            }
            out += first ? "" : ", ";
            out += *item;
        }
        if (!take_symbol(")")) {
            return give_up();
        }
        out += ')';
        return out;
    }

    std::optional<std::string> primary() {
        if (done()) {
            return give_up();
        }

        // A grouped expression adds nothing: the canonical form parenthesises
        // every operator anyway, so the parentheses a server added and the
        // ones a person wrote both disappear here.
        if (take_symbol("(")) {
            auto inner = expression();
            if (!inner) {
                return std::nullopt;
            }
            if (!take_symbol(")")) {
                return give_up();
            }
            return inner;
        }

        const SqlToken& token = tokens_[at_];

        // `_binary'a'`, the one introducer kept: one operand.
        if (binary_introducer(token) && at_ + 1 < tokens_.size() &&
            tokens_[at_ + 1].kind == SqlToken::Kind::string) {
            at_ += 2;
            return upper(token.text) + spell(tokens_[at_ - 1]);
        }

        switch (token.kind) {
        case SqlToken::Kind::number:
        case SqlToken::Kind::string:
        case SqlToken::Kind::blob:
            ++at_;
            return spell(token);
        case SqlToken::Kind::identifier:
            ++at_;
            return qualified(spell(token));
        case SqlToken::Kind::symbol:
            return give_up();
        case SqlToken::Kind::word:
            break;
        }

        // CASE, a subquery and a cast each have a shape of their own. Falling
        // back on them is cheaper than being subtly wrong about them.
        if (word("CASE") || word("SELECT") || word("EXISTS") || word("CAST")) {
            return give_up();
        }

        ++at_;
        const std::string name = spell(token);

        if (symbol("(")) {
            auto arguments = call_arguments();
            if (!arguments) {
                return std::nullopt;
            }
            return name + *arguments;
        }
        return qualified(name);
    }

    /// `schema.table.column`, which a CHECK may name even though nothing
    /// Schemata writes does.
    std::optional<std::string> qualified(std::string name) {
        while (take_symbol(".")) {
            if (done() || (tokens_[at_].kind != SqlToken::Kind::word &&
                           tokens_[at_].kind != SqlToken::Kind::identifier)) {
                return give_up();
            }
            name += '.';
            name += spell(tokens_[at_++]);
        }
        return name;
    }

    std::optional<std::string> call_arguments() {
        if (!take_symbol("(")) {
            return give_up();
        }
        if (take_symbol(")")) {
            return std::string("()");
        }
        // `count(*)` is the one argument that is not an expression.
        if (take_symbol("*")) {
            if (!take_symbol(")")) {
                return give_up();
            }
            return std::string("(*)");
        }
        std::string out = "(";
        for (bool first = true;; first = false) {
            if (!first && !take_symbol(",")) {
                break;
            }
            auto item = expression();
            if (!item) {
                return std::nullopt;
            }
            out += first ? "" : ", ";
            out += *item;
        }
        if (!take_symbol(")")) {
            return give_up();
        }
        return out + ')';
    }
};

} // namespace

std::string normalise_check(std::string_view expression, bool backslash_escapes) {
    const auto tokens = without_introducers(tokenize(expression, backslash_escapes));
    if (tokens.empty()) {
        return {};
    }
    Parser     parser(tokens);
    const auto canonical = parser.run();
    return canonical ? *canonical : flat(tokens);
}

std::string mysql_check_clause(std::string_view clause) {
    std::string out;
    out.reserve(clause.size());
    for (std::size_t i = 0; i < clause.size(); ++i) {
        const char c = clause[i];
        if (c == '\'') {
            // A quote nothing escapes: this is the clause as written, not
            // the escaped form, and it is already what it says.
            return std::string(clause);
        }
        if (c == '\\' && i + 1 < clause.size()) {
            if (const auto meant = server_escape(clause[i + 1])) {
                out += *meant;
                ++i;
                continue;
            }
        }
        out += c;
    }
    return out;
}

std::vector<std::string> check_terms(std::string_view expression, bool backslash_escapes) {
    const auto tokens = without_introducers(tokenize(expression, backslash_escapes));
    if (tokens.empty()) {
        return {};
    }
    Parser     parser(tokens);
    const auto canonical = parser.run();
    if (!canonical) {
        return {flat(tokens)};
    }
    return parser.terms_of(*canonical);
}

} // namespace schemata::detail
