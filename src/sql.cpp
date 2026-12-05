#include "internal.hpp"

#include <cstdlib>
#include <limits>
#include <set>

namespace minidb::internal {
namespace {

enum class TokenKind { End, Identifier, Number, String, Symbol };
struct Token { TokenKind kind{TokenKind::End}; std::string text; std::size_t pos{0}; };

class Lexer {
public:
    explicit Lexer(const std::string& source) : source_(source) {}
    std::vector<Token> scan() {
        std::vector<Token> tokens;
        while (true) {
            skip_space();
            if (pos_ >= source_.size()) { tokens.push_back({TokenKind::End, "", pos_}); break; }
            const std::size_t start = pos_;
            const char c = source_[pos_];
            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
                ++pos_;
                while (pos_ < source_.size() && (std::isalnum(static_cast<unsigned char>(source_[pos_])) || source_[pos_] == '_')) ++pos_;
                tokens.push_back({TokenKind::Identifier, source_.substr(start, pos_ - start), start});
            } else if (std::isdigit(static_cast<unsigned char>(c))) {
                ++pos_;
                while (pos_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[pos_]))) ++pos_;
                if (pos_ < source_.size() && source_[pos_] == '.') {
                    ++pos_;
                    while (pos_ < source_.size() && std::isdigit(static_cast<unsigned char>(source_[pos_]))) ++pos_;
                }
                tokens.push_back({TokenKind::Number, source_.substr(start, pos_ - start), start});
            } else if (c == '\'') {
                ++pos_;
                std::string value;
                bool closed = false;
                while (pos_ < source_.size()) {
                    char ch = source_[pos_++];
                    if (ch == '\'') {
                        if (pos_ < source_.size() && source_[pos_] == '\'') { value += '\''; ++pos_; }
                        else { closed = true; break; }
                    } else value += ch;
                }
                if (!closed) throw DbError("Unterminated string literal", start);
                tokens.push_back({TokenKind::String, value, start});
            } else {
                std::string symbol(1, source_[pos_++]);
                if (pos_ < source_.size()) {
                    const std::string pair = symbol + source_[pos_];
                    if (pair == "<=" || pair == ">=" || pair == "<>" || pair == "!=") { symbol = pair; ++pos_; }
                }
                if (std::string("(),.*;+-/=<>").find(symbol.front()) == std::string::npos && symbol.size() == 1)
                    throw DbError(std::string("Unexpected character: ") + symbol, start);
                tokens.push_back({TokenKind::Symbol, symbol, start});
            }
        }
        return tokens;
    }
private:
    const std::string& source_;
    std::size_t pos_{0};
    void skip_space() {
        while (pos_ < source_.size()) {
            if (std::isspace(static_cast<unsigned char>(source_[pos_]))) { ++pos_; continue; }
            if (pos_ + 1 < source_.size() && source_[pos_] == '-' && source_[pos_ + 1] == '-') {
                pos_ += 2; while (pos_ < source_.size() && source_[pos_] != '\n') ++pos_; continue;
            }
            if (pos_ + 1 < source_.size() && source_[pos_] == '/' && source_[pos_ + 1] == '*') {
                const auto begin = pos_; pos_ += 2; bool closed = false;
                while (pos_ + 1 < source_.size()) { if (source_[pos_] == '*' && source_[pos_ + 1] == '/') { pos_ += 2; closed = true; break; } ++pos_; }
                if (!closed) throw DbError("Unterminated block comment", begin);
                continue;
            }
            break;
        }
    }
};

class Parser {
public:
    explicit Parser(const std::string& sql) : tokens_(Lexer(sql).scan()) {}
    Statement parse() {
        Statement stmt;
        if (match("CREATE")) stmt = parse_create();
        else if (match("DROP")) stmt = parse_drop();
        else if (match("USE")) { stmt.type = StmtType::Use; stmt.name = identifier(); }
        else if (match("SHOW")) stmt = parse_show();
        else if (match("DESCRIBE") || match("DESC")) { stmt.type = StmtType::Describe; stmt.table = identifier(); }
        else if (match("INSERT")) stmt = parse_insert();
        else if (match("UPDATE")) stmt = parse_update();
        else if (match("DELETE")) stmt = parse_delete();
        else if (match("SELECT")) stmt = parse_select();
        else if (match("BEGIN")) { match("TRANSACTION"); stmt.type = StmtType::Begin; }
        else if (match("COMMIT")) stmt.type = StmtType::Commit;
        else if (match("ROLLBACK")) stmt.type = StmtType::Rollback;
        else fail("Expected a supported SQL statement");
        match_symbol(";");
        if (current().kind != TokenKind::End) fail("Unexpected token after statement");
        return stmt;
    }
private:
    std::vector<Token> tokens_;
    std::size_t pos_{0};
    const Token& current() const { return tokens_[pos_]; }
    const Token& previous() const { return tokens_[pos_ - 1]; }
    bool check(const std::string& text) const { return current().kind == TokenKind::Identifier && upper(current().text) == upper(text); }
    bool symbol(const std::string& text) const { return current().kind == TokenKind::Symbol && current().text == text; }
    bool match(const std::string& text) { if (!check(text)) return false; ++pos_; return true; }
    bool match_symbol(const std::string& text) { if (!symbol(text)) return false; ++pos_; return true; }
    [[noreturn]] void fail(const std::string& message) const { throw DbError(message + " near '" + current().text + "'", current().pos); }
    void expect(const std::string& text) { if (!match(text)) fail("Expected " + text); }
    void expect_symbol(const std::string& text) { if (!match_symbol(text)) fail("Expected " + text); }
    std::string identifier() {
        if (current().kind != TokenKind::Identifier) fail("Expected identifier");
        const auto name = current().text; ++pos_; validate_identifier(name); return name;
    }
    std::string qualified_name() {
        auto name = identifier();
        if (match_symbol(".")) name += "." + identifier();
        return name;
    }
    int nonnegative_integer() {
        if (current().kind != TokenKind::Number) fail("Expected a nonnegative integer");
        if (current().text.find_first_not_of("0123456789") != std::string::npos) fail("Expected a nonnegative integer");
        try {
            const auto value = std::stoll(current().text);
            if (value < 0 || value > std::numeric_limits<int>::max()) fail("Integer is out of range");
            ++pos_; return static_cast<int>(value);
        } catch (const std::invalid_argument&) { fail("Invalid integer"); }
          catch (const std::out_of_range&) { fail("Integer is out of range"); }
    }

    Statement parse_create() {
        Statement stmt;
        if (match("DATABASE")) { stmt.type = StmtType::CreateDatabase; stmt.name = identifier(); return stmt; }
        if (match("TABLE")) { stmt.type = StmtType::CreateTable; stmt.table = identifier(); parse_table_definition(stmt); return stmt; }
        stmt.flag = match("UNIQUE");
        expect("INDEX");
        stmt.type = StmtType::CreateIndex; stmt.name = identifier(); expect("ON"); stmt.table = identifier();
        expect_symbol("("); stmt.extra = identifier(); expect_symbol(")"); return stmt;
    }
    Statement parse_drop() {
        Statement stmt;
        if (match("DATABASE")) stmt.type = StmtType::DropDatabase;
        else if (match("TABLE")) stmt.type = StmtType::DropTable;
        else if (match("INDEX")) {
            stmt.type = StmtType::DropIndex; stmt.name = identifier();
            if (match("ON")) stmt.table = identifier();
            return stmt;
        } else fail("Expected DATABASE, TABLE or INDEX");
        stmt.name = identifier();
        if (stmt.type == StmtType::DropTable) stmt.table = stmt.name;
        return stmt;
    }
    Statement parse_show() {
        Statement stmt;
        if (match("DATABASES")) stmt.type = StmtType::ShowDatabases;
        else if (match("TABLES")) stmt.type = StmtType::ShowTables;
        else if (match("INDEXES")) { stmt.type = StmtType::ShowIndexes; expect("FROM"); stmt.table = identifier(); }
        else fail("Expected DATABASES, TABLES or INDEXES");
        return stmt;
    }
    void parse_table_definition(Statement& stmt) {
        expect_symbol("(");
        do {
            if (match("PRIMARY")) {
                expect("KEY"); expect_symbol("("); const auto col = identifier(); expect_symbol(")");
                set_column_constraint(stmt.columns, col, true, true, false);
            } else if (match("UNIQUE")) {
                expect_symbol("("); const auto col = identifier(); expect_symbol(")");
                set_column_constraint(stmt.columns, col, false, true, false);
            } else if (match("FOREIGN")) {
                expect("KEY"); expect_symbol("("); const auto col = identifier(); expect_symbol(")");
                expect("REFERENCES"); const auto ref_table = identifier(); expect_symbol("("); const auto ref_col = identifier(); expect_symbol(")");
                set_column_constraint(stmt.columns, col, false, false, true, ref_table, ref_col);
            } else {
                Column col; col.name = identifier();
                if (match("INT") || match("INTEGER") || match("BIGINT")) col.type = DataType::Int;
                else if (match("DOUBLE") || match("REAL")) col.type = DataType::Double;
                else if (match("BOOLEAN") || match("BOOL")) col.type = DataType::Boolean;
                else if (match("VARCHAR") || match("TEXT")) {
                    col.type = DataType::VarChar; col.varchar_length = 65535;
                    if (match_symbol("(")) { col.varchar_length = static_cast<std::size_t>(nonnegative_integer()); expect_symbol(")"); if (col.varchar_length == 0) fail("VARCHAR length must be positive"); }
                } else fail("Expected a supported data type");
                while (true) {
                    if (match("NOT")) { expect("NULL"); col.not_null = true; }
                    else if (match("NULL")) col.not_null = false;
                    else if (match("PRIMARY")) { expect("KEY"); col.primary_key = col.unique = col.not_null = true; }
                    else if (match("UNIQUE")) col.unique = true;
                    else if (match("REFERENCES")) { col.references_table = identifier(); expect_symbol("("); col.references_column = identifier(); expect_symbol(")"); }
                    else break;
                }
                stmt.columns.push_back(std::move(col));
            }
        } while (match_symbol(","));
        expect_symbol(")");
        if (stmt.columns.empty()) fail("A table must contain at least one column");
    }
    void set_column_constraint(std::vector<Column>& columns, const std::string& name, bool primary, bool unique, bool foreign,
                               const std::string& ref_table = "", const std::string& ref_col = "") {
        for (auto& col : columns) if (lower(col.name) == lower(name)) {
            if (primary) col.primary_key = col.unique = col.not_null = true;
            if (unique) col.unique = true;
            if (foreign) { col.references_table = ref_table; col.references_column = ref_col; }
            return;
        }
        fail("Constraint refers to an unknown or not-yet-declared column: " + name);
    }
    Statement parse_insert() {
        Statement stmt; stmt.type = StmtType::Insert;
        expect("INTO"); stmt.table = identifier();
        if (match_symbol("(")) { do { stmt.column_names.push_back(identifier()); } while (match_symbol(",")); expect_symbol(")"); }
        expect("VALUES");
        do {
            expect_symbol("("); std::vector<ExprPtr> row;
            if (!symbol(")")) { do { row.push_back(expression()); } while (match_symbol(",")); }
            expect_symbol(")"); stmt.values.push_back(std::move(row));
        } while (match_symbol(","));
        return stmt;
    }
    Statement parse_update() {
        Statement stmt; stmt.type = StmtType::Update; stmt.table = identifier(); expect("SET");
        do { auto name = identifier(); expect_symbol("="); stmt.assignments.emplace_back(name, expression()); } while (match_symbol(","));
        if (match("WHERE")) stmt.where = expression();
        return stmt;
    }
    Statement parse_delete() {
        Statement stmt; stmt.type = StmtType::Delete; expect("FROM"); stmt.table = identifier();
        if (match("WHERE")) stmt.where = expression();
        return stmt;
    }
    Statement parse_select() {
        Statement stmt; stmt.type = StmtType::Select;
        do {
            SelectItem item; item.expr = expression();
            if (match("AS")) item.alias = identifier();
            stmt.items.push_back(std::move(item));
        } while (match_symbol(","));
        expect("FROM"); stmt.table = identifier(); stmt.alias = table_alias();
        while (true) {
            JoinDef join;
            if (match("INNER")) { expect("JOIN"); }
            else if (match("LEFT")) { match("OUTER"); expect("JOIN"); join.left = true; }
            else if (match("JOIN")) {}
            else break;
            join.table = identifier(); join.alias = table_alias(); expect("ON"); join.on = expression(); stmt.joins.push_back(std::move(join));
        }
        if (match("WHERE")) stmt.where = expression();
        if (match("GROUP")) { expect("BY"); do { stmt.group_by.push_back(expression()); } while (match_symbol(",")); }
        if (match("HAVING")) stmt.having = expression();
        if (match("ORDER")) {
            expect("BY");
            do { OrderDef order; order.expr = expression(); if (match("DESC")) order.descending = true; else match("ASC"); stmt.order_by.push_back(std::move(order)); } while (match_symbol(","));
        }
        if (match("LIMIT")) {
            stmt.limit = nonnegative_integer();
            if (match("OFFSET")) stmt.offset = nonnegative_integer();
        } else if (match("OFFSET")) stmt.offset = nonnegative_integer();
        return stmt;
    }
    std::string table_alias() {
        if (match("AS")) return identifier();
        static const std::set<std::string> reserved = {"WHERE","GROUP","HAVING","ORDER","LIMIT","OFFSET","INNER","LEFT","JOIN","ON"};
        if (current().kind == TokenKind::Identifier && !reserved.count(upper(current().text))) return identifier();
        return "";
    }
    ExprPtr expression() { return or_expr(); }
    ExprPtr binary(ExprPtr left, const std::string& op, ExprPtr right) {
        auto expr = std::make_shared<Expr>(); expr->kind = Expr::Kind::Binary; expr->op = op; expr->left = std::move(left); expr->right = std::move(right); return expr;
    }
    ExprPtr or_expr() { auto expr = and_expr(); while (match("OR")) expr = binary(expr, "OR", and_expr()); return expr; }
    ExprPtr and_expr() { auto expr = not_expr(); while (match("AND")) expr = binary(expr, "AND", not_expr()); return expr; }
    ExprPtr not_expr() {
        if (match("NOT")) {
            auto expr = std::make_shared<Expr>(); expr->kind = Expr::Kind::Unary; expr->op = "NOT"; expr->left = not_expr(); return expr;
        }
        return comparison_expr();
    }
    ExprPtr comparison_expr() {
        auto expr = additive_expr();
        if (match("IS")) {
            const bool negate = match("NOT");
            expect("NULL");
            auto unary = std::make_shared<Expr>();
            unary->kind = Expr::Kind::Unary;
            unary->op = negate ? "IS NOT NULL" : "IS NULL";
            unary->left = expr;
            return unary;
        }
        if (current().kind == TokenKind::Symbol && std::set<std::string>{"=","<","<=",">",">=","<>","!="}.count(current().text)) {
            const auto op = current().text; ++pos_; expr = binary(expr, op, additive_expr());
        }
        return expr;
    }
    ExprPtr additive_expr() {
        auto expr = multiplicative_expr();
        while (symbol("+") || symbol("-")) { const auto op = current().text; ++pos_; expr = binary(expr, op, multiplicative_expr()); }
        return expr;
    }
    ExprPtr multiplicative_expr() {
        auto expr = unary_expr();
        while (symbol("*") || symbol("/")) { const auto op = current().text; ++pos_; expr = binary(expr, op, unary_expr()); }
        return expr;
    }
    ExprPtr unary_expr() {
        if (match_symbol("-") || match_symbol("+")) {
            if (previous().text == "-" && current().kind == TokenKind::Number && current().text == "9223372036854775808") {
                auto expr = std::make_shared<Expr>(); expr->literal = Value::integer_value(std::numeric_limits<std::int64_t>::min()); ++pos_; return expr;
            }
            auto expr = std::make_shared<Expr>(); expr->kind = Expr::Kind::Unary; expr->op = upper(previous().text); expr->left = unary_expr(); return expr;
        }
        return primary_expr();
    }
    ExprPtr primary_expr() {
        auto expr = std::make_shared<Expr>();
        if (match_symbol("(")) { expr = expression(); expect_symbol(")"); return expr; }
        if (match_symbol("*")) { expr->kind = Expr::Kind::Star; return expr; }
        if (current().kind == TokenKind::String) {
            expr->kind = Expr::Kind::Literal; expr->literal = Value::string_value(current().text); ++pos_; return expr;
        }
        if (current().kind == TokenKind::Number) {
            expr->kind = Expr::Kind::Literal;
            try {
                if (current().text.find('.') != std::string::npos) expr->literal = Value::double_value(std::stod(current().text));
                else expr->literal = Value::integer_value(std::stoll(current().text));
            } catch (const std::exception&) { fail("Invalid numeric literal"); }
            ++pos_; return expr;
        }
        if (match("NULL")) { expr->kind = Expr::Kind::Literal; expr->literal = Value::null(); return expr; }
        if (match("TRUE")) { expr->kind = Expr::Kind::Literal; expr->literal = Value::boolean_value(true); return expr; }
        if (match("FALSE")) { expr->kind = Expr::Kind::Literal; expr->literal = Value::boolean_value(false); return expr; }
        if (current().kind == TokenKind::Identifier) {
            const auto name = qualified_name();
            if (match_symbol("(")) {
                expr->kind = Expr::Kind::Function; expr->name = upper(name);
                if (!symbol(")")) { do { expr->args.push_back(expression()); } while (match_symbol(",")); }
                expect_symbol(")");
            } else { expr->kind = Expr::Kind::Column; expr->name = name; }
            return expr;
        }
        fail("Expected expression");
    }
};

} // namespace

Statement parse_statement(const std::string& sql) { return Parser(sql).parse(); }

} // namespace minidb::internal
