#include "minidb/minidb.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <limits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

std::string csv_cell(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) return value;
    std::string escaped = "\"";
    for (char c : value) { if (c == '\"') escaped += "\"\""; else escaped += c; }
    return escaped + "\"";
}
std::string json_string(const std::string& value) {
    std::ostringstream out; out << '"';
    for (unsigned char c : value) {
        switch (c) {
            case '"': out << "\\\""; break; case '\\': out << "\\\\"; break;
            case '\n': out << "\\n"; break; case '\r': out << "\\r"; break; case '\t': out << "\\t"; break;
            default: if (c < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c); else out << c;
        }
    }
    out << '"'; return out.str();
}

void print_result(const minidb::QueryResult& result, const std::string& format, bool timer) {
    if (format == "json") {
        std::cout << "[";
        for (std::size_t r = 0; r < result.rows.size(); ++r) {
            if (r) std::cout << ","; std::cout << "{";
            for (std::size_t c = 0; c < result.columns.size(); ++c) {
                if (c) std::cout << ",";
                const auto& value = result.rows[r][c];
                std::cout << json_string(result.columns[c]) << ":";
                if (value.is_null) std::cout << "null";
                else if (value.type == minidb::DataType::VarChar) std::cout << json_string(value.text);
                else if (value.type == minidb::DataType::Boolean) std::cout << (value.boolean ? "true" : "false");
                else if (value.type == minidb::DataType::Double) std::cout << std::setprecision(std::numeric_limits<double>::max_digits10) << value.floating;
                else std::cout << value.integer;
            }
            std::cout << "}";
        }
        std::cout << "]\n";
    } else if (format == "csv") {
        for (std::size_t c = 0; c < result.columns.size(); ++c) { if (c) std::cout << ","; std::cout << csv_cell(result.columns[c]); }
        if (!result.columns.empty()) std::cout << "\n";
        for (const auto& row : result.rows) {
            for (std::size_t c = 0; c < row.size(); ++c) { if (c) std::cout << ","; std::cout << csv_cell(row[c].to_string()); }
            std::cout << "\n";
        }
    } else {
        std::vector<std::size_t> widths;
        for (const auto& column : result.columns) widths.push_back(column.size());
        for (const auto& row : result.rows) for (std::size_t c = 0; c < row.size(); ++c) widths[c] = std::max(widths[c], row[c].to_string().size());
        auto line = [&] { if (widths.empty()) return; std::cout << "+"; for (auto width : widths) std::cout << std::string(width + 2, '-') << "+"; std::cout << "\n"; };
        if (!widths.empty()) {
            line(); std::cout << "|";
            for (std::size_t c = 0; c < widths.size(); ++c) std::cout << " " << std::left << std::setw(static_cast<int>(widths[c])) << result.columns[c] << " |";
            std::cout << "\n"; line();
            for (const auto& row : result.rows) {
                std::cout << "|";
                for (std::size_t c = 0; c < widths.size(); ++c) std::cout << " " << std::left << std::setw(static_cast<int>(widths[c])) << row[c].to_string() << " |";
                std::cout << "\n";
            }
            line(); std::cout << result.rows.size() << " row(s)\n";
        }
    }
    if (!result.message.empty() && format == "table") std::cout << result.message << "\n";
    if (format != "table" && result.message.find("committed to WAL") != std::string::npos) std::cerr << result.message << "\n";
    if (timer) std::cout << "Time: " << std::fixed << std::setprecision(3) << result.elapsed_ms << " ms\n";
}

void help() {
    std::cout << "MiniDB CLI\n"
              << "  minidb_cli --data DIR [--database DB] [--execute SQL | --file FILE] [--format table|csv|json]\n"
              << "Meta commands: .help .databases .use DB .tables .schema TABLE .indexes TABLE .timer on|off .exit\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
#ifdef _WIN32
        int wide_count = 0;
        auto* wide_args = CommandLineToArgvW(GetCommandLineW(), &wide_count);
        if (!wide_args) throw minidb::DbError("Cannot read command line");
        std::vector<std::string> utf8_args;
        for (int i = 0; i < wide_count; ++i) {
            const int size = WideCharToMultiByte(CP_UTF8, 0, wide_args[i], -1, nullptr, 0, nullptr, nullptr);
            std::string value(static_cast<std::size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide_args[i], -1, value.data(), size, nullptr, nullptr);
            value.pop_back(); utf8_args.push_back(std::move(value));
        }
        LocalFree(wide_args);
        std::vector<char*> argv_utf8;
        for (auto& value : utf8_args) argv_utf8.push_back(value.data());
        argc = wide_count; argv = argv_utf8.data();
        SetConsoleCP(CP_UTF8); SetConsoleOutputCP(CP_UTF8);
#endif
        std::string data = "./data", database, execute, file, format = "table";
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            auto value = [&](const std::string& name) -> std::string {
                if (++i >= argc) throw minidb::DbError("Missing value for " + name); return argv[i];
            };
            if (arg == "--data") data = value(arg);
            else if (arg == "--database") database = value(arg);
            else if (arg == "--execute" || arg == "-e") execute = value(arg);
            else if (arg == "--file" || arg == "-f") file = value(arg);
            else if (arg == "--format") format = value(arg);
            else if (arg == "--help" || arg == "-h") { help(); return 0; }
            else throw minidb::DbError("Unknown option: " + arg);
        }
        if (format != "table" && format != "csv" && format != "json") throw minidb::DbError("Invalid output format");
        if (!execute.empty() && !file.empty()) throw minidb::DbError("Use either --execute or --file, not both");
        minidb::Engine engine(std::filesystem::u8path(data));
        minidb::Session session(engine);
        if (!database.empty()) session.execute("USE " + database);
        if (!file.empty()) {
            std::ifstream input(std::filesystem::u8path(file));
            if (!input) throw minidb::DbError("Cannot open SQL file: " + file);
            execute.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        }
        if (!execute.empty() || !file.empty()) {
            for (const auto& statement : minidb::split_sql_statements(execute)) print_result(session.execute(statement), format, false);
            return 0;
        }
        std::cout << "MiniDB 1.0.0 — type .help for help\n";
        bool timer = false;
        std::string line, sql;
        while (std::cout << (sql.empty() ? "minidb> " : "     -> ") && std::getline(std::cin, line)) {
            try {
            if (sql.empty() && !line.empty() && line.front() == '.') {
                std::istringstream command(line); std::string name; command >> name;
                if (name == ".exit" || name == ".quit") break;
                if (name == ".help") { help(); continue; }
                if (name == ".timer") { std::string mode; command >> mode; timer = mode == "on"; std::cout << "Timer " << (timer ? "on" : "off") << "\n"; continue; }
                if (name == ".databases") { print_result(session.execute("SHOW DATABASES"), format, timer); continue; }
                if (name == ".tables") { print_result(session.execute("SHOW TABLES"), format, timer); continue; }
                std::string object; command >> object;
                if (name == ".use" && !object.empty()) { print_result(session.execute("USE " + object), format, timer); continue; }
                if (name == ".schema" && !object.empty()) { print_result(session.execute("DESCRIBE " + object), format, timer); continue; }
                if (name == ".indexes" && !object.empty()) { print_result(session.execute("SHOW INDEXES FROM " + object), format, timer); continue; }
                std::cout << "Unknown or incomplete meta command\n"; continue;
            }
            sql += line + "\n";
            const auto prefix = minidb::sql_complete_prefix(sql);
            if (!prefix) continue;
            const auto batch = sql.substr(0, prefix); sql.erase(0, prefix);
            for (const auto& statement : minidb::split_sql_statements(batch)) print_result(session.execute(statement), format, timer);
            if (minidb::split_sql_statements(sql).empty()) sql.clear();
            } catch (const std::exception& error) { std::cerr << "Error: " << error.what() << "\n"; }
        }
        if (!minidb::split_sql_statements(sql).empty()) { std::cerr << "Error: Incomplete SQL at end of input; finish statements with ';'\n"; return 1; }
        return 0;
    } catch (const minidb::DbError& error) {
        std::cerr << "Error at " << error.position() << ": " << error.what() << "\n"; return 1;
    } catch (const std::exception& error) {
        std::cerr << "Fatal error: " << error.what() << "\n"; return 2;
    }
}
