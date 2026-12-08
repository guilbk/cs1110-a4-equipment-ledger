#include "inventory.hpp"

#include <cstdint>
#include <exception>
#include <fstream>
#include <initializer_list>
#include <istream>
#include <iterator>
#include <map>
#include <ostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace inventory {

namespace {

constexpr std::int64_t max_quantity = 1000000000;
constexpr std::size_t max_name_length = 32;
constexpr std::string_view journal_header = "event_id,op,sku,from,to,qty";

std::string in_quotes(std::string_view text) {
    static const char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte >= 0x7F) {
            out += "\\x";
            out += hex[byte >> 4];
            out += hex[byte & 0x0F];
        } else {
            out += c;
        }
    }
    out += '"';
    return out;
}

std::string quantity_problem(std::string_view text, std::int64_t& value) {
    if (text.empty()) {
        return "value is missing";
    }
    if (text.front() == '-' || text.front() == '+') {
        return "sign is not allowed";
    }
    for (const char c : text) {
        if (c == '.') {
            return "fractions are not allowed";
        }
        if (c < '0' || c > '9') {
            return "only decimal digits are allowed";
        }
    }
    if (text.size() > 1 && text.front() == '0') {
        return "leading zeros are not allowed";
    }
    value = 0;
    if (text.size() <= 10) {
        for (const char c : text) {
            value = value * 10 + (c - '0');
        }
    }
    if (text.size() > 10 || value < 1 || value > max_quantity) {
        return "must be between 1 and 1000000000";
    }
    return {};
}

bool is_json_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

class ConfigParser {
public:
    explicit ConfigParser(const std::string& text) : text_(text) {}

    Config parse() {
        for (const char c : text_) {
            if (static_cast<unsigned char>(c) > 0x7F) {
                fail("config must be ASCII without a byte order mark");
            }
        }
        skip_space();
        expect('{', "config must be a JSON object");
        skip_space();
        if (peek() == '}') {
            fail("missing field \"max_stock\"");
        }
        bool has_max_stock = false;
        std::int64_t max_stock = 0;
        while (true) {
            skip_space();
            const std::string key = read_key();
            if (key != "max_stock") {
                fail("unknown field " + in_quotes(key));
            }
            if (has_max_stock) {
                fail("duplicate field \"max_stock\"");
            }
            skip_space();
            expect(':', "expected ':' after \"max_stock\"");
            skip_space();
            const std::string_view value = read_value();
            const std::string problem = quantity_problem(value, max_stock);
            if (!problem.empty()) {
                fail("invalid max_stock " + in_quotes(value) + ": " + problem);
            }
            has_max_stock = true;
            skip_space();
            if (peek() == '}') {
                ++pos_;
                break;
            }
            expect(',', "expected ',' or '}' after the value of \"max_stock\"");
            skip_space();
            if (peek() == '}') {
                fail("trailing comma before '}'");
            }
        }
        skip_space();
        if (pos_ != text_.size()) {
            fail("unexpected characters after the config object");
        }
        return Config{max_stock};
    }

private:
    [[noreturn]] void fail(const std::string& reason) const {
        throw std::runtime_error(reason);
    }

    char peek() const {
        return pos_ < text_.size() ? text_[pos_] : '\0';
    }

    void skip_space() {
        while (pos_ < text_.size() && is_json_space(text_[pos_])) {
            ++pos_;
        }
    }

    void expect(char wanted, const char* reason) {
        if (pos_ >= text_.size() || text_[pos_] != wanted) {
            fail(reason);
        }
        ++pos_;
    }

    std::string read_key() {
        if (peek() != '"') {
            fail("expected a field name in double quotes");
        }
        ++pos_;
        const std::size_t start = pos_;
        while (pos_ < text_.size() && text_[pos_] != '"') {
            const char c = text_[pos_];
            if (c == '\\' || static_cast<unsigned char>(c) < 0x20) {
                fail("field names must be written literally");
            }
            ++pos_;
        }
        if (pos_ == text_.size()) {
            fail("unterminated field name");
        }
        std::string key = text_.substr(start, pos_ - start);
        ++pos_;
        return key;
    }

    std::string_view read_value() {
        if (peek() == '"') {
            fail("max_stock must be a number, not a string");
        }
        const std::size_t start = pos_;
        while (pos_ < text_.size() && !is_json_space(text_[pos_]) && text_[pos_] != ','
               && text_[pos_] != '}') {
            ++pos_;
        }
        return std::string_view(text_).substr(start, pos_ - start);
    }

    const std::string& text_;
    std::size_t pos_ = 0;
};

struct Event {
    std::string id;
    std::string op;
    std::string sku;
    std::string from;
    std::string to;
    std::int64_t qty = 0;
};

[[noreturn]] void fail_at(std::size_t line_number, const std::string& reason) {
    throw std::runtime_error("line " + std::to_string(line_number) + ": " + reason);
}

bool is_name(std::string_view text) {
    if (text.empty() || text.size() > max_name_length) {
        return false;
    }
    for (const char c : text) {
        const bool allowed = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

std::vector<std::string_view> split_fields(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = line.find(',', start);
        if (comma == std::string_view::npos) {
            fields.push_back(line.substr(start));
            return fields;
        }
        fields.push_back(line.substr(start, comma - start));
        start = comma + 1;
    }
}

Event parse_event(std::string_view line, std::size_t line_number) {
    if (line.empty()) {
        fail_at(line_number, "empty line");
    }
    const std::vector<std::string_view> fields = split_fields(line);
    if (fields.size() != 6) {
        fail_at(line_number, "expected 6 fields, found " + std::to_string(fields.size()));
    }
    if (!is_name(fields[0])) {
        fail_at(line_number, "invalid event_id " + in_quotes(fields[0]));
    }
    Event event;
    event.id = std::string(fields[0]);
    const std::string prefix = "event " + event.id + ": ";

    event.op = std::string(fields[1]);
    if (event.op != "RECEIVE" && event.op != "MOVE" && event.op != "ISSUE") {
        fail_at(line_number, prefix + "unknown op " + in_quotes(fields[1]));
    }
    if (!is_name(fields[2])) {
        fail_at(line_number, prefix + "invalid sku " + in_quotes(fields[2]));
    }
    event.sku = std::string(fields[2]);
    if (!fields[3].empty() && !is_name(fields[3])) {
        fail_at(line_number, prefix + "invalid from " + in_quotes(fields[3]));
    }
    event.from = std::string(fields[3]);
    if (!fields[4].empty() && !is_name(fields[4])) {
        fail_at(line_number, prefix + "invalid to " + in_quotes(fields[4]));
    }
    event.to = std::string(fields[4]);

    if (event.op == "RECEIVE" && (!event.from.empty() || event.to.empty())) {
        fail_at(line_number, prefix + "RECEIVE needs an empty from and a warehouse in to");
    }
    if (event.op == "MOVE" && (event.from.empty() || event.to.empty() || event.from == event.to)) {
        fail_at(line_number, prefix + "MOVE needs two different warehouses in from and to");
    }
    if (event.op == "ISSUE" && (event.from.empty() || !event.to.empty())) {
        fail_at(line_number, prefix + "ISSUE needs a warehouse in from and an empty to");
    }

    const std::string problem = quantity_problem(fields[5], event.qty);
    if (!problem.empty()) {
        fail_at(line_number, prefix + "invalid qty " + in_quotes(fields[5]) + ": " + problem);
    }
    return event;
}

bool read_line(std::istream& input, std::string& line) {
    if (!std::getline(input, line)) {
        return false;
    }
    const bool ended_with_newline = !input.eof();
    if (ended_with_newline && !line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    return true;
}

struct SeenEvent {
    Event event;
    std::size_t line_number = 0;
};

std::string first_difference(const Event& first, const Event& repeat) {
    const auto describe = [](const char* field, const std::string& was, const std::string& now) {
        return std::string(field) + " " + in_quotes(was) + " vs " + in_quotes(now);
    };
    if (first.op != repeat.op) {
        return describe("op", first.op, repeat.op);
    }
    if (first.sku != repeat.sku) {
        return describe("sku", first.sku, repeat.sku);
    }
    if (first.from != repeat.from) {
        return describe("from", first.from, repeat.from);
    }
    if (first.to != repeat.to) {
        return describe("to", first.to, repeat.to);
    }
    if (first.qty != repeat.qty) {
        return describe("qty", std::to_string(first.qty), std::to_string(repeat.qty));
    }
    return {};
}

using StockMap = std::map<std::pair<std::string, std::string>, std::int64_t>;

std::int64_t stock_of(const StockMap& stock, const std::string& warehouse, const std::string& sku) {
    const auto found = stock.find({warehouse, sku});
    return found == stock.end() ? 0 : found->second;
}

void apply_event(StockMap& stock, const Event& event, std::int64_t max_stock, std::size_t line_number) {
    const std::string action =
        "event " + event.id + ": cannot " + event.op + " " + std::to_string(event.qty) + " " + event.sku;
    if (event.op != "RECEIVE") {
        const std::int64_t available = stock_of(stock, event.from, event.sku);
        if (available < event.qty) {
            fail_at(line_number, action + " from " + event.from + ": only "
                                     + std::to_string(available) + " in stock");
        }
    }
    if (event.op != "ISSUE") {
        const std::int64_t current = stock_of(stock, event.to, event.sku);
        if (current > max_stock - event.qty) {
            fail_at(line_number, action + " to " + event.to + ": it already has "
                                     + std::to_string(current) + " and max_stock is "
                                     + std::to_string(max_stock));
        }
    }
    if (event.op != "RECEIVE") {
        stock[{event.from, event.sku}] -= event.qty;
    }
    if (event.op != "ISSUE") {
        stock[{event.to, event.sku}] += event.qty;
    }
}

std::string json_string(const std::string& text) {
    static const char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20) {
            out += "\\u00";
            out += hex[byte >> 4];
            out += hex[byte & 0x0F];
        } else {
            out += c;
        }
    }
    out += '"';
    return out;
}

std::string display(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

int report_failure(std::ostream& errors, const std::filesystem::path& path, const std::string& reason) {
    errors << display(path) << ": " << reason << '\n';
    return 1;
}

void remove_quietly(const std::filesystem::path& path) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

std::string random_suffix() {
    static const char digits[] = "0123456789abcdef";
    std::random_device device;
    std::string suffix;
    for (int part = 0; part < 2; ++part) {
        std::uint32_t value = device();
        for (int i = 0; i < 8; ++i) {
            suffix += digits[value & 0x0F];
            value >>= 4;
        }
    }
    return suffix;
}

std::filesystem::path unused_temporary_path(const std::filesystem::path& destination) {
    for (int attempt = 0; attempt < 10; ++attempt) {
        std::filesystem::path candidate = destination;
        candidate += ".tmp-" + random_suffix();
        std::error_code error;
        if (!std::filesystem::exists(candidate, error) && !error) {
            return candidate;
        }
    }
    throw std::runtime_error("cannot choose a name for the temporary file");
}

class FilePublisher final : public ReportPublisher {
public:
    void publish(const std::filesystem::path& destination, std::string_view json) override {
        const std::filesystem::path temporary = unused_temporary_path(destination);
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot create temporary file " + display(temporary));
        }
        output.write(json.data(), static_cast<std::streamsize>(json.size()));
        output.close();
        if (!output) {
            remove_quietly(temporary);
            throw std::runtime_error("cannot write temporary file " + display(temporary));
        }
        std::error_code error;
        std::filesystem::rename(temporary, destination, error);
        if (error) {
            remove_quietly(temporary);
            throw std::runtime_error("cannot replace the report: " + error.message());
        }
    }
};

}  // namespace

Config read_config(std::istream& input) {
    const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad()) {
        throw std::runtime_error("cannot read the config");
    }
    return ConfigParser(text).parse();
}

Report replay(std::istream& csv, const Config& config) {
    std::string line;
    if (!read_line(csv, line)) {
        fail_at(1, "missing header, expected " + std::string(journal_header));
    }
    if (line != journal_header) {
        fail_at(1, "header must be exactly " + std::string(journal_header));
    }
    StockMap stock;
    std::unordered_map<std::string, SeenEvent> seen;
    Report report;
    std::size_t line_number = 1;
    while (read_line(csv, line)) {
        ++line_number;
        Event event = parse_event(line, line_number);
        const auto previous = seen.find(event.id);
        if (previous != seen.end()) {
            const std::string difference = first_difference(previous->second.event, event);
            if (!difference.empty()) {
                fail_at(line_number, "event " + event.id + ": conflicts with line "
                                         + std::to_string(previous->second.line_number) + " ("
                                         + difference + ")");
            }
            ++report.duplicates;
            continue;
        }
        apply_event(stock, event, config.max_stock, line_number);
        ++report.applied;
        const std::string id = event.id;
        seen.emplace(id, SeenEvent{std::move(event), line_number});
    }
    if (csv.bad()) {
        throw std::runtime_error("cannot read the journal");
    }
    for (const auto& [key, qty] : stock) {
        if (qty > 0) {
            report.stock.push_back(StockEntry{key.first, key.second, qty});
            report.total_units += qty;
        }
    }
    return report;
}

std::string render_json(const Report& report) {
    std::string json = "{\n";
    json += "  \"applied\": " + std::to_string(report.applied) + ",\n";
    json += "  \"duplicates\": " + std::to_string(report.duplicates) + ",\n";
    json += "  \"total_units\": " + std::to_string(report.total_units) + ",\n";
    if (report.stock.empty()) {
        json += "  \"stock\": []\n";
    } else {
        json += "  \"stock\": [\n";
        for (std::size_t i = 0; i < report.stock.size(); ++i) {
            const StockEntry& entry = report.stock[i];
            json += "    {\"warehouse\": " + json_string(entry.warehouse) + ", \"sku\": "
                    + json_string(entry.sku) + ", \"qty\": " + std::to_string(entry.qty) + "}";
            json += i + 1 < report.stock.size() ? ",\n" : "\n";
        }
        json += "  ]\n";
    }
    json += "}\n";
    return json;
}

int run_with_publisher(const std::filesystem::path& config_path,
                       const std::filesystem::path& events_path,
                       const std::filesystem::path& report_path,
                       ReportPublisher& publisher,
                       std::ostream& errors) {
    for (const auto* input_path : {&config_path, &events_path}) {
        std::error_code ignored;
        if (std::filesystem::is_directory(*input_path, ignored)) {
            return report_failure(errors, *input_path, "is a directory, not a file");
        }
    }
    Config config{};
    {
        std::ifstream input(config_path, std::ios::binary);
        if (!input) {
            return report_failure(errors, config_path, "cannot open the file for reading");
        }
        try {
            config = read_config(input);
        } catch (const std::exception& error) {
            return report_failure(errors, config_path, error.what());
        }
    }
    std::string json;
    {
        std::ifstream input(events_path, std::ios::binary);
        if (!input) {
            return report_failure(errors, events_path, "cannot open the file for reading");
        }
        try {
            json = render_json(replay(input, config));
        } catch (const std::exception& error) {
            return report_failure(errors, events_path, error.what());
        }
    }
    try {
        publisher.publish(report_path, json);
    } catch (const std::exception& error) {
        return report_failure(errors, report_path, error.what());
    }
    return 0;
}

int run(const std::filesystem::path& config_path,
        const std::filesystem::path& events_path,
        const std::filesystem::path& report_path,
        std::ostream& errors) {
    FilePublisher publisher;
    return run_with_publisher(config_path, events_path, report_path, publisher, errors);
}

}  // namespace inventory
