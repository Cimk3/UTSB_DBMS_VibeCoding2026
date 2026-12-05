#include "internal.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <cmath>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace minidb {

DbError::DbError(const std::string& message, std::size_t position)
    : std::runtime_error(message), position_(position) {}
std::size_t DbError::position() const noexcept { return position_; }

Value Value::null(DataType value_type) { Value v; v.type = value_type; return v; }
Value Value::integer_value(std::int64_t value) {
    Value v; v.type = DataType::Int; v.is_null = false; v.integer = value; return v;
}
Value Value::double_value(double value) {
    if (!std::isfinite(value)) throw DbError("Non-finite numeric result");
    Value v; v.type = DataType::Double; v.is_null = false; v.floating = value == 0.0 ? 0.0 : value; return v;
}
Value Value::string_value(std::string value) {
    Value v; v.type = DataType::VarChar; v.is_null = false; v.text = std::move(value); return v;
}
Value Value::boolean_value(bool value) {
    Value v; v.type = DataType::Boolean; v.is_null = false; v.boolean = value; return v;
}
std::string Value::to_string() const {
    if (is_null) return "NULL";
    switch (type) {
        case DataType::Int: return std::to_string(integer);
        case DataType::Double: {
            std::ostringstream out; out << std::setprecision(15) << floating; return out.str();
        }
        case DataType::VarChar: return text;
        case DataType::Boolean: return boolean ? "TRUE" : "FALSE";
    }
    return "NULL";
}
std::string Value::key() const {
    if (is_null) return "N:";
    switch (type) {
        case DataType::Int: return "I:" + std::to_string(integer);
        case DataType::Double: {
            std::ostringstream out; out << "D:" << std::hexfloat << floating; return out.str();
        }
        case DataType::VarChar: return "S:" + text;
        case DataType::Boolean: return std::string("B:") + (boolean ? "1" : "0");
    }
    return "N:";
}
bool operator==(const Value& lhs, const Value& rhs) {
    if (lhs.is_null || rhs.is_null) return lhs.is_null && rhs.is_null;
    if ((lhs.type == DataType::Int || lhs.type == DataType::Double) &&
        (rhs.type == DataType::Int || rhs.type == DataType::Double)) {
        return internal::compare_numbers(lhs, rhs) == 0;
    }
    if (lhs.type != rhs.type) return false;
    if (lhs.type == DataType::Int) return lhs.integer == rhs.integer;
    if (lhs.type == DataType::Double) return lhs.floating == rhs.floating;
    if (lhs.type == DataType::VarChar) return lhs.text == rhs.text;
    return lhs.boolean == rhs.boolean;
}

struct BPlusTree::Node {
    bool leaf{true};
    std::vector<std::string> keys;
    std::vector<std::unique_ptr<Node>> children;
    std::vector<std::vector<std::int64_t>> values;
    Node* next{nullptr};
};
struct BPlusTree::Split {
    bool valid{false};
    std::string key;
    std::unique_ptr<Node> right;
};

BPlusTree::BPlusTree(std::size_t order) : root_(std::make_unique<Node>()), order_(std::max<std::size_t>(4, order)) {}
BPlusTree::~BPlusTree() = default;
BPlusTree::BPlusTree(BPlusTree&&) noexcept = default;
BPlusTree& BPlusTree::operator=(BPlusTree&&) noexcept = default;
BPlusTree::Node* BPlusTree::first_leaf() const {
    Node* node = root_.get();
    while (node && !node->leaf) node = node->children.front().get();
    return node;
}
void BPlusTree::clear() { root_ = std::make_unique<Node>(); size_ = 0; }
std::size_t BPlusTree::size() const { return size_; }

std::vector<std::int64_t> BPlusTree::find(const std::string& key) const {
    Node* node = root_.get();
    while (!node->leaf) {
        auto it = std::upper_bound(node->keys.begin(), node->keys.end(), key);
        node = node->children[static_cast<std::size_t>(it - node->keys.begin())].get();
    }
    auto it = std::lower_bound(node->keys.begin(), node->keys.end(), key);
    if (it == node->keys.end() || *it != key) return {};
    return node->values[static_cast<std::size_t>(it - node->keys.begin())];
}

BPlusTree::Split BPlusTree::insert_recursive(Node* node, const std::string& key, std::int64_t rid) {
    if (node->leaf) {
        auto it = std::lower_bound(node->keys.begin(), node->keys.end(), key);
        auto pos = static_cast<std::size_t>(it - node->keys.begin());
        if (it != node->keys.end() && *it == key) {
            auto& rids = node->values[pos];
            if (std::find(rids.begin(), rids.end(), rid) == rids.end()) { rids.push_back(rid); ++size_; }
        } else {
            node->keys.insert(it, key);
            node->values.insert(node->values.begin() + static_cast<std::ptrdiff_t>(pos),
                                std::vector<std::int64_t>{rid});
            ++size_;
        }
    } else {
        auto it = std::upper_bound(node->keys.begin(), node->keys.end(), key);
        auto pos = static_cast<std::size_t>(it - node->keys.begin());
        auto split = insert_recursive(node->children[pos].get(), key, rid);
        if (split.valid) {
            auto key_it = std::lower_bound(node->keys.begin(), node->keys.end(), split.key);
            auto key_pos = static_cast<std::size_t>(key_it - node->keys.begin());
            node->keys.insert(key_it, split.key);
            node->children.insert(node->children.begin() + static_cast<std::ptrdiff_t>(key_pos + 1),
                                  std::move(split.right));
        }
    }
    Split result;
    if (node->keys.size() < order_) return result;
    auto right = std::make_unique<Node>();
    right->leaf = node->leaf;
    const std::size_t mid = node->keys.size() / 2;
    result.valid = true;
    if (node->leaf) {
        result.key = node->keys[mid];
        right->keys.assign(node->keys.begin() + static_cast<std::ptrdiff_t>(mid), node->keys.end());
        right->values.assign(std::make_move_iterator(node->values.begin() + static_cast<std::ptrdiff_t>(mid)),
                             std::make_move_iterator(node->values.end()));
        node->keys.resize(mid);
        node->values.resize(mid);
        right->next = node->next;
        node->next = right.get();
    } else {
        result.key = node->keys[mid];
        right->keys.assign(node->keys.begin() + static_cast<std::ptrdiff_t>(mid + 1), node->keys.end());
        right->children.assign(std::make_move_iterator(node->children.begin() + static_cast<std::ptrdiff_t>(mid + 1)),
                               std::make_move_iterator(node->children.end()));
        node->keys.resize(mid);
        node->children.resize(mid + 1);
    }
    result.right = std::move(right);
    return result;
}

void BPlusTree::insert(const std::string& key, std::int64_t rid) {
    auto split = insert_recursive(root_.get(), key, rid);
    if (split.valid) {
        auto root = std::make_unique<Node>();
        root->leaf = false;
        root->keys.push_back(split.key);
        root->children.push_back(std::move(root_));
        root->children.push_back(std::move(split.right));
        root_ = std::move(root);
    }
}

void BPlusTree::remove(const std::string& key, std::int64_t rid) {
    Node* node = root_.get();
    while (!node->leaf) {
        auto it = std::upper_bound(node->keys.begin(), node->keys.end(), key);
        node = node->children[static_cast<std::size_t>(it - node->keys.begin())].get();
    }
    auto it = std::lower_bound(node->keys.begin(), node->keys.end(), key);
    if (it == node->keys.end() || *it != key) return;
    auto pos = static_cast<std::size_t>(it - node->keys.begin());
    auto& rids = node->values[pos];
    auto rid_it = std::find(rids.begin(), rids.end(), rid);
    if (rid_it == rids.end()) return;
    rids.erase(rid_it);
    --size_;
    if (rids.empty()) {
        node->keys.erase(it);
        node->values.erase(node->values.begin() + static_cast<std::ptrdiff_t>(pos));
    }
}

std::vector<std::pair<std::string, std::int64_t>> BPlusTree::entries() const {
    std::vector<std::pair<std::string, std::int64_t>> result;
    for (Node* leaf = first_leaf(); leaf; leaf = leaf->next) {
        for (std::size_t i = 0; i < leaf->keys.size(); ++i)
            for (auto rid : leaf->values[i]) result.emplace_back(leaf->keys[i], rid);
    }
    return result;
}

int Table::column_index(const std::string& name) const {
    const auto wanted = internal::lower(name);
    for (std::size_t i = 0; i < columns.size(); ++i)
        if (internal::lower(columns[i].name) == wanted) return static_cast<int>(i);
    return -1;
}

TableHeap::TableHeap(Table& table) : table_(table) {}
std::int64_t TableHeap::insert(std::vector<Value> values) {
    if (table_.next_rid == std::numeric_limits<std::int64_t>::max()) throw DbError("Row identifier exhausted");
    Row row; row.rid = table_.next_rid++; row.values = std::move(values); table_.rows.push_back(std::move(row));
    return table_.rows.back().rid;
}
std::optional<Row> TableHeap::get(std::int64_t rid) const {
    auto it = std::find_if(table_.rows.begin(), table_.rows.end(), [rid](const Row& row) { return row.rid == rid; });
    if (it == table_.rows.end()) return std::nullopt;
    return *it;
}
bool TableHeap::update(std::int64_t rid, const std::vector<Value>& values) {
    for (auto& row : table_.rows) {
        if (row.rid == rid) { row.values = values; return true; }
    }
    return false;
}
bool TableHeap::remove(std::int64_t rid) {
    auto old = table_.rows.size();
    table_.rows.erase(std::remove_if(table_.rows.begin(), table_.rows.end(), [rid](const Row& row) { return row.rid == rid; }), table_.rows.end());
    return old != table_.rows.size();
}
std::vector<Row> TableHeap::scan() const { return table_.rows; }

std::uint32_t DiskManager::checksum(const std::uint8_t* data, std::size_t size) {
    std::uint32_t hash = 2166136261u;
    for (std::size_t i = 0; i < size; ++i) { hash ^= data[i]; hash *= 16777619u; }
    return hash;
}

std::vector<std::uint8_t> DiskManager::read_page(const std::filesystem::path& path, std::uint32_t page_id) const {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw DbError("Cannot open page file: " + path.u8string());
    in.seekg(static_cast<std::streamoff>(page_id) * PAGE_SIZE);
    std::vector<std::uint8_t> data(PAGE_SIZE, 0);
    in.read(reinterpret_cast<char*>(data.data()), PAGE_SIZE);
    if (in.gcount() != static_cast<std::streamsize>(PAGE_SIZE)) throw DbError("Incomplete database page");
    return data;
}
void DiskManager::write_page(const std::filesystem::path& path, std::uint32_t page_id,
                             const std::vector<std::uint8_t>& data) const {
    if (data.size() != PAGE_SIZE) throw DbError("A raw page must be exactly 8192 bytes");
    std::filesystem::create_directories(path.parent_path());
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    if (!file) { file.open(path, std::ios::binary | std::ios::out); file.close(); file.open(path, std::ios::binary | std::ios::in | std::ios::out); }
    if (!file) throw DbError("Cannot create page file: " + path.u8string());
    file.seekp(static_cast<std::streamoff>(page_id) * PAGE_SIZE);
    file.write(reinterpret_cast<const char*>(data.data()), PAGE_SIZE);
    file.flush();
    if (!file) throw DbError("Failed to write database page");
}

void DiskManager::write_paged_atomic(const std::filesystem::path& path,
                                     const std::vector<std::uint8_t>& payload) const {
    namespace fs = std::filesystem;
    fs::create_directories(path.parent_path());
    const std::size_t count = std::max<std::size_t>(1, (payload.size() + PAGE_SIZE - 64) / (PAGE_SIZE - 64));
    std::vector<std::uint8_t> bytes(count * PAGE_SIZE, 0);
    std::size_t offset = 0;
    for (std::size_t page = 0; page < count; ++page) {
        const std::size_t pos = page * PAGE_SIZE;
        const std::size_t amount = std::min(PAGE_SIZE - 64, payload.size() - offset);
        std::memcpy(bytes.data() + pos, "MDBP", 4);
        const std::uint32_t id = static_cast<std::uint32_t>(page);
        const std::uint32_t size = static_cast<std::uint32_t>(amount);
        const std::uint32_t pages = static_cast<std::uint32_t>(count);
        std::memcpy(bytes.data() + pos + 4, &id, 4);
        std::memcpy(bytes.data() + pos + 8, &size, 4);
        std::memcpy(bytes.data() + pos + 12, &pages, 4);
        if (amount) std::memcpy(bytes.data() + pos + 64, payload.data() + offset, amount);
        const auto sum = checksum(bytes.data() + pos + 64, amount);
        std::memcpy(bytes.data() + pos + 16, &sum, 4);
        offset += amount;
    }
    internal::write_file_atomic(path, bytes);
}

std::vector<std::uint8_t> DiskManager::read_paged(const std::filesystem::path& path) const {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw DbError("Cannot open database file: " + path.u8string());
    in.seekg(0, std::ios::end);
    const auto length = in.tellg();
    in.seekg(0);
    if (length <= 0 || length % static_cast<std::streamoff>(PAGE_SIZE) != 0) throw DbError("Invalid paged database file length");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
    in.read(reinterpret_cast<char*>(bytes.data()), length);
    std::vector<std::uint8_t> payload;
    std::optional<std::uint32_t> expected_pages;
    for (std::size_t pos = 0; pos < bytes.size(); pos += PAGE_SIZE) {
        if (std::memcmp(bytes.data() + pos, "MDBP", 4) != 0) throw DbError("Invalid database page magic");
        std::uint32_t id, size, pages, sum;
        std::memcpy(&id, bytes.data() + pos + 4, 4);
        std::memcpy(&size, bytes.data() + pos + 8, 4);
        std::memcpy(&pages, bytes.data() + pos + 12, 4);
        std::memcpy(&sum, bytes.data() + pos + 16, 4);
        if (id != pos / PAGE_SIZE || size > PAGE_SIZE - 64) throw DbError("Invalid database page header");
        if (expected_pages && *expected_pages != pages) throw DbError("Inconsistent database page count");
        expected_pages = pages;
        const auto actual = checksum(bytes.data() + pos + 64, size);
        if (actual != sum) throw DbError("Database page checksum mismatch");
        payload.insert(payload.end(), bytes.begin() + static_cast<std::ptrdiff_t>(pos + 64),
                       bytes.begin() + static_cast<std::ptrdiff_t>(pos + 64 + size));
    }
    if (!expected_pages || *expected_pages != bytes.size() / PAGE_SIZE) throw DbError("Truncated database file");
    return payload;
}

BufferPool::BufferPool(DiskManager& disk, std::filesystem::path path, std::size_t capacity)
    : disk_(disk), path_(std::move(path)), capacity_(std::max<std::size_t>(1, capacity)) {}
BufferPool::Frame& BufferPool::load(std::uint32_t page_id) {
    auto it = frames_.find(page_id);
    if (it == frames_.end()) { evict_if_needed(); Frame frame; frame.page_id = page_id; frame.data = disk_.read_page(path_, page_id); it = frames_.emplace(page_id, std::move(frame)).first; }
    it->second.tick = ++tick_;
    return it->second;
}
void BufferPool::evict_if_needed() {
    if (frames_.size() < capacity_) return;
    auto candidate = frames_.end();
    for (auto it = frames_.begin(); it != frames_.end(); ++it)
        if (it->second.pins == 0 && (candidate == frames_.end() || it->second.tick < candidate->second.tick)) candidate = it;
    if (candidate == frames_.end()) throw DbError("All buffer pool pages are pinned");
    if (candidate->second.dirty) disk_.write_page(path_, candidate->first, candidate->second.data);
    frames_.erase(candidate);
}
std::vector<std::uint8_t> BufferPool::read(std::uint32_t page_id) { return load(page_id).data; }
void BufferPool::write(std::uint32_t page_id, const std::vector<std::uint8_t>& data) {
    if (data.size() != PAGE_SIZE) throw DbError("A raw page must be exactly 8192 bytes");
    auto& frame = load(page_id); frame.data = data; frame.dirty = true; frame.tick = ++tick_;
}
void BufferPool::pin(std::uint32_t page_id) { ++load(page_id).pins; }
void BufferPool::unpin(std::uint32_t page_id) {
    auto it = frames_.find(page_id); if (it == frames_.end() || it->second.pins <= 0) throw DbError("Page is not pinned"); --it->second.pins;
}
void BufferPool::flush() { for (auto& [id, frame] : frames_) if (frame.dirty) { disk_.write_page(path_, id, frame.data); frame.dirty = false; } }
std::size_t BufferPool::size() const { return frames_.size(); }

std::vector<std::string> split_sql_statements(const std::string& script) {
    std::vector<std::string> result;
    std::string current;
    bool quoted = false, line_comment = false, block_comment = false;
    bool has_code = false;
    for (std::size_t i = 0; i < script.size(); ++i) {
        char c = script[i], next = i + 1 < script.size() ? script[i + 1] : '\0';
        if (line_comment) { current += c; if (c == '\n') line_comment = false; continue; }
        if (block_comment) { current += c; if (c == '*' && next == '/') { current += next; ++i; block_comment = false; } continue; }
        if (!quoted && c == '-' && next == '-') { current += c; current += next; ++i; line_comment = true; continue; }
        if (!quoted && c == '/' && next == '*') { current += c; current += next; ++i; block_comment = true; continue; }
        if (!std::isspace(static_cast<unsigned char>(c)) && c != ';') has_code = true;
        current += c;
        if (c == '\'') {
            if (quoted && next == '\'') { current += next; ++i; }
            else quoted = !quoted;
        } else if (c == ';' && !quoted) {
            if (has_code) result.push_back(current);
            current.clear();
            has_code = false;
        }
    }
    if (has_code || quoted || block_comment) result.push_back(current);
    return result;
}

std::size_t sql_complete_prefix(const std::string& script) {
    bool quoted = false, line_comment = false, block_comment = false;
    std::size_t end = 0;
    for (std::size_t i = 0; i < script.size(); ++i) {
        const char c = script[i], next = i + 1 < script.size() ? script[i + 1] : '\0';
        if (line_comment) { if (c == '\n') line_comment = false; continue; }
        if (block_comment) { if (c == '*' && next == '/') { ++i; block_comment = false; } continue; }
        if (!quoted && c == '-' && next == '-') { ++i; line_comment = true; continue; }
        if (!quoted && c == '/' && next == '*') { ++i; block_comment = true; continue; }
        if (c == '\'') { if (quoted && next == '\'') ++i; else quoted = !quoted; }
        else if (!quoted && c == ';') end = i + 1;
    }
    return end;
}

namespace internal {
int compare_numbers(const Value& lhs, const Value& rhs) {
    if (lhs.type == DataType::Int && rhs.type == DataType::Int)
        return lhs.integer < rhs.integer ? -1 : lhs.integer > rhs.integer ? 1 : 0;
    if (lhs.type == DataType::Double && rhs.type == DataType::Double)
        return lhs.floating < rhs.floating ? -1 : lhs.floating > rhs.floating ? 1 : 0;
    const bool int_left = lhs.type == DataType::Int;
    const auto integer = int_left ? lhs.integer : rhs.integer;
    const auto floating = int_left ? rhs.floating : lhs.floating;
    int result;
    if (floating >= 9223372036854775808.0) result = -1;
    else if (floating < -9223372036854775808.0) result = 1;
    else {
        const auto truncated = static_cast<std::int64_t>(floating);
        result = integer < truncated ? -1 : integer > truncated ? 1 :
                 (floating > static_cast<double>(truncated) ? -1 : floating < static_cast<double>(truncated) ? 1 : 0);
    }
    return int_left ? result : -result;
}

void sync_file(const std::filesystem::path& path) {
#ifdef _WIN32
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) throw DbError("Cannot open file for durable flush");
    const bool ok = FlushFileBuffers(handle) != 0;
    CloseHandle(handle);
#else
    const int handle = ::open(path.c_str(), O_RDWR);
    if (handle < 0) throw DbError("Cannot open file for durable flush");
    const bool ok = ::fsync(handle) == 0;
    ::close(handle);
#endif
    if (!ok) throw DbError("Durable file flush failed");
}

std::shared_ptr<void> lock_directory(const std::filesystem::path& path) {
#ifdef _WIN32
    HANDLE handle = CreateFileW((path / ".minidb.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) throw DbError("Data directory is already in use or cannot be locked");
    return std::shared_ptr<void>(handle, [](void* h) { CloseHandle(h); });
#else
    const int handle = ::open((path / ".minidb.lock").c_str(), O_CREAT | O_RDWR, 0600);
    if (handle < 0) throw DbError("Cannot open data directory lock");
    if (::flock(handle, LOCK_EX | LOCK_NB) != 0) { ::close(handle); throw DbError("Data directory is already in use"); }
    return std::shared_ptr<void>(new int(handle), [](void* p) { const int h = *static_cast<int*>(p); ::close(h); delete static_cast<int*>(p); });
#endif
}

void write_file_atomic(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    auto temp = path; temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) throw DbError("Cannot create temporary database file");
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) throw DbError("Failed to flush database file");
    }
    sync_file(temp);
#ifdef _WIN32
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw DbError("Failed to replace database file atomically");
#else
    std::filesystem::rename(temp, path);
    const int directory = ::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY);
    if (directory >= 0) { ::fsync(directory); ::close(directory); }
#endif
}

void validate_identifier(const std::string& name) {
    if (name.empty() || !(std::isalpha(static_cast<unsigned char>(name.front())) || name.front() == '_'))
        throw DbError("Invalid identifier: " + name);
    for (char c : name) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) throw DbError("Invalid identifier: " + name);
}
std::string data_type_name(DataType type) {
    switch (type) {
        case DataType::Int: return "BIGINT";
        case DataType::Double: return "DOUBLE";
        case DataType::VarChar: return "VARCHAR";
        case DataType::Boolean: return "BOOLEAN";
    }
    return "UNKNOWN";
}
} // namespace internal
} // namespace minidb
