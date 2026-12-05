#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace minidb {

inline constexpr std::size_t PAGE_SIZE = 8192;

class DbError : public std::runtime_error {
public:
    explicit DbError(const std::string& message, std::size_t position = 0);
    std::size_t position() const noexcept;
private:
    std::size_t position_;
};

enum class DataType : std::uint8_t { Int = 1, Double = 2, VarChar = 3, Boolean = 4 };

struct Value {
    DataType type{DataType::Int};
    bool is_null{true};
    std::int64_t integer{0};
    double floating{0.0};
    std::string text;
    bool boolean{false};

    static Value null(DataType type = DataType::Int);
    static Value integer_value(std::int64_t value);
    static Value double_value(double value);
    static Value string_value(std::string value);
    static Value boolean_value(bool value);
    std::string to_string() const;
    std::string key() const;
};

bool operator==(const Value& lhs, const Value& rhs);

struct Column {
    std::string name;
    DataType type{DataType::Int};
    std::size_t varchar_length{255};
    bool not_null{false};
    bool primary_key{false};
    bool unique{false};
    std::string references_table;
    std::string references_column;
};

struct Row {
    std::int64_t rid{0};
    std::vector<Value> values;
};

class BPlusTree {
public:
    explicit BPlusTree(std::size_t order = 16);
    ~BPlusTree();
    BPlusTree(BPlusTree&&) noexcept;
    BPlusTree& operator=(BPlusTree&&) noexcept;
    BPlusTree(const BPlusTree&) = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;
    void insert(const std::string& key, std::int64_t rid);
    void remove(const std::string& key, std::int64_t rid);
    std::vector<std::int64_t> find(const std::string& key) const;
    std::vector<std::pair<std::string, std::int64_t>> entries() const;
    void clear();
    std::size_t size() const;
private:
    struct Node;
    struct Split;
    std::unique_ptr<Node> root_;
    std::size_t order_;
    std::size_t size_{0};
    Node* first_leaf() const;
    Split insert_recursive(Node* node, const std::string& key, std::int64_t rid);
};

struct Index {
    std::string name;
    std::string column;
    bool unique{false};
    BPlusTree tree;
    bool constraint_owned{false};
};

struct Table {
    std::string name;
    std::vector<Column> columns;
    std::vector<Row> rows;
    std::map<std::string, Index> indexes;
    std::int64_t next_rid{1};
    std::unordered_map<std::int64_t, std::size_t> rid_positions;
    int column_index(const std::string& name) const;
};

class TableHeap {
public:
    explicit TableHeap(Table& table);
    std::int64_t insert(std::vector<Value> values);
    std::optional<Row> get(std::int64_t rid) const;
    bool update(std::int64_t rid, const std::vector<Value>& values);
    bool remove(std::int64_t rid);
    std::vector<Row> scan() const;
private:
    Table& table_;
};

class DiskManager {
public:
    std::vector<std::uint8_t> read_page(const std::filesystem::path& path, std::uint32_t page_id) const;
    void write_page(const std::filesystem::path& path, std::uint32_t page_id,
                    const std::vector<std::uint8_t>& data) const;
    std::vector<std::uint8_t> read_paged(const std::filesystem::path& path) const;
    void write_paged_atomic(const std::filesystem::path& path,
                            const std::vector<std::uint8_t>& payload) const;
    static std::uint32_t checksum(const std::uint8_t* data, std::size_t size);
};

class BufferPool {
public:
    BufferPool(DiskManager& disk, std::filesystem::path path, std::size_t capacity);
    std::vector<std::uint8_t> read(std::uint32_t page_id);
    void write(std::uint32_t page_id, const std::vector<std::uint8_t>& data);
    void pin(std::uint32_t page_id);
    void unpin(std::uint32_t page_id);
    void flush();
    std::size_t size() const;
private:
    struct Frame {
        std::uint32_t page_id{0};
        std::vector<std::uint8_t> data;
        bool dirty{false};
        int pins{0};
        std::uint64_t tick{0};
    };
    DiskManager& disk_;
    std::filesystem::path path_;
    std::size_t capacity_;
    std::uint64_t tick_{0};
    std::unordered_map<std::uint32_t, Frame> frames_;
    Frame& load(std::uint32_t page_id);
    void evict_if_needed();
};

struct QueryResult {
    std::vector<std::string> columns;
    std::vector<std::vector<Value>> rows;
    std::size_t affected_rows{0};
    std::string message;
    double elapsed_ms{0.0};
};

enum class FilterOp { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, IsNull, IsNotNull };
struct TableFilter {
    std::string column;
    FilterOp op{FilterOp::Equal};
    Value value;
};
struct TableQuery {
    std::vector<TableFilter> filters;
    std::string order_column;
    bool descending{false};
    std::size_t offset{0};
    std::size_t limit{50};
};
struct TablePage {
    std::vector<Column> columns;
    std::vector<Row> rows;
    std::size_t total_rows{0};
    std::size_t offset{0};
};
struct IndexInfo {
    std::string name;
    std::string column;
    bool unique{false};
    bool constraint_owned{false};
};

class Engine {
public:
    explicit Engine(std::filesystem::path data_root);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    std::vector<std::string> list_databases() const;
    void create_database(const std::string& name);
    void drop_database(const std::string& name);
    const std::filesystem::path& data_root() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    friend class Session;
};

class Session {
public:
    explicit Session(Engine& engine);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    QueryResult execute(const std::string& sql);
    std::vector<QueryResult> execute_script(const std::string& script, bool stop_on_error = true);
    std::string current_database() const;
    bool in_transaction() const;
    std::vector<std::string> tables();
    std::vector<Column> describe(const std::string& table);
    void clear_database();
    TablePage browse_table(const std::string& table, const TableQuery& query = {});
    std::vector<IndexInfo> indexes(const std::string& table);
    QueryResult create_table(const std::string& name, const std::vector<Column>& columns);
    QueryResult insert_row(const std::string& table, const std::vector<Value>& values);
    QueryResult update_row(const std::string& table, const Row& expected, const std::vector<Value>& values);
    QueryResult delete_rows(const std::string& table, const std::vector<Row>& expected);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::vector<std::string> split_sql_statements(const std::string& script);
std::size_t sql_complete_prefix(const std::string& script);

} // namespace minidb
