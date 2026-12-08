#include "inventory.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void require(bool condition, const std::string& message) {
    require(condition, message.c_str());
}

void require_contains(const std::string& text, const std::string& part) {
    require(text.find(part) != std::string::npos, "expected \"" + part + "\" in \"" + text + "\"");
}

const std::string header = "event_id,op,sku,from,to,qty\n";

inventory::Report replay_text(const std::string& journal, std::int64_t max_stock) {
    std::istringstream input(journal);
    return inventory::replay(input, inventory::Config{max_stock});
}

std::string replay_error(const std::string& journal, std::int64_t max_stock) {
    try {
        replay_text(journal, max_stock);
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    throw std::runtime_error("journal should be rejected: " + journal);
}

std::string config_error(const std::string& text) {
    std::istringstream input(text);
    try {
        inventory::read_config(input);
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    throw std::runtime_error("config should be rejected: " + text);
}

void accepts_config_with_whitespace() {
    std::istringstream input("{\n  \"max_stock\" : 5\n}\n");
    require(inventory::read_config(input).max_stock == 5, "max_stock should be 5");
}

void accepts_config_bounds_and_crlf() {
    std::istringstream low("{\"max_stock\":1}");
    require(inventory::read_config(low).max_stock == 1, "max_stock 1 should be accepted");
    std::istringstream high("\r\n\t{\r\n\t\"max_stock\"\t:\t1000000000\r\n}\r\n");
    require(inventory::read_config(high).max_stock == 1000000000,
            "max_stock 1000000000 should be accepted");
}

void rejects_invalid_config() {
    const char* const cases[] = {
        "",
        "  \n",
        "{}",
        "[10]",
        "{\"max_stock\": 0}",
        "{\"max_stock\": 1000000001}",
        "{\"max_stock\": 99999999999999999999}",
        "{\"max_stock\": 010}",
        "{\"max_stock\": -5}",
        "{\"max_stock\": +5}",
        "{\"max_stock\": 5.0}",
        "{\"max_stock\": 1e3}",
        "{\"max_stock\": \"5\"}",
        "{\"max_stock\": }",
        "{\"max_stock\" 5}",
        "{max_stock: 5}",
        "{\"Max_stock\": 5}",
        "{\"max_stock\": 5,}",
        "{\"max_stock\": 5, \"max_stock\": 5}",
        "{\"max_stock\": 5, \"limit\": 1}",
        "{\"max_stock\": 5",
        "{\"max_stock\": 5}}",
        "{\"max_stock\": 5} x",
        "\xEF\xBB\xBF{\"max_stock\": 5}",
    };
    for (const char* text : cases) {
        config_error(text);
    }
}

void config_errors_name_the_problem() {
    const struct {
        const char* text;
        const char* reason;
    } cases[] = {
        {"{\"max_stock\": 5, \"max_stock\": 5}", "duplicate field"},
        {"{\"max_stock\": 5, \"limit\": 1}", "unknown field \"limit\""},
        {"{\"max_stock\": 5,}", "trailing comma"},
        {"{}", "missing field"},
        {"{\"max_stock\": 010}", "leading zeros"},
        {"{\"max_stock\": 2.5}", "fractions"},
    };
    for (const auto& c : cases) {
        require_contains(config_error(c.text), c.reason);
    }
}

void accepts_header_only_journal() {
    const char* const journals[] = {
        "event_id,op,sku,from,to,qty",
        "event_id,op,sku,from,to,qty\n",
        "event_id,op,sku,from,to,qty\r\n",
    };
    for (const char* journal : journals) {
        const auto report = replay_text(journal, 5);
        require(report.applied == 0 && report.duplicates == 0 && report.total_units == 0
                    && report.stock.empty(),
                "header-only journal should give an empty report");
    }
}

void rejects_bad_header() {
    const char* const journals[] = {
        "",
        "\n",
        "event_id,op,sku,from,to\n",
        "event_id,op,sku,from,to,qty,note\n",
        "EVENT_ID,OP,SKU,FROM,TO,QTY\n",
        "event_id,op,sku,from,to,qty \n",
        " event_id,op,sku,from,to,qty\n",
        "event_id;op;sku;from;to;qty\n",
        "E1,RECEIVE,SCOPE,,LAB_A,1\n",
    };
    for (const char* journal : journals) {
        require_contains(replay_error(journal, 5), "line 1");
    }
}

void rejects_empty_lines() {
    require_contains(replay_error(header + "\nE1,RECEIVE,SCOPE,,LAB_A,1\n", 5), "line 2: empty line");
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,1\r\n\r\nE2,RECEIVE,SCOPE,,LAB_A,1\r\n", 5),
                     "line 3: empty line");
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,1\n\n", 5), "line 3: empty line");
}

void rejects_malformed_records() {
    const struct {
        const char* record;
        const char* reason;
    } cases[] = {
        {"E1,RECEIVE,SCOPE,,LAB_A", "expected 6 fields, found 5"},
        {"E1,RECEIVE,SCOPE,,LAB_A,1,", "expected 6 fields, found 7"},
        {"E1 RECEIVE SCOPE LAB_A 1", "expected 6 fields, found 1"},
        {"E 1,RECEIVE,SCOPE,,LAB_A,1", "invalid event_id"},
        {"e1,RECEIVE,SCOPE,,LAB_A,1", "invalid event_id"},
        {",RECEIVE,SCOPE,,LAB_A,1", "invalid event_id"},
        {"E1, RECEIVE,SCOPE,,LAB_A,1", "unknown op"},
        {"E1,receive,SCOPE,,LAB_A,1", "unknown op"},
        {"E1,TRANSFER,SCOPE,,LAB_A,1", "unknown op"},
        {"E1,RECEIVE,Scope,,LAB_A,1", "invalid sku"},
        {"E1,RECEIVE,,,LAB_A,1", "invalid sku"},
        {"E1,RECEIVE,SC\rOPE,,LAB_A,1", "invalid sku"},
        {"E1,RECEIVE,SCOPE,,LAB-A,1", "invalid to"},
        {"E1,ISSUE,SCOPE,LAB A,,1", "invalid from"},
        {"E1,RECEIVE,SCOPE,,LAB_A,1 ", "invalid qty"},
        {"E1,RECEIVE,SCOPE,,LAB_A,0", "invalid qty"},
        {"E1,RECEIVE,SCOPE,,LAB_A,01", "leading zeros"},
        {"E1,RECEIVE,SCOPE,,LAB_A,-1", "sign"},
        {"E1,RECEIVE,SCOPE,,LAB_A,+1", "sign"},
        {"E1,RECEIVE,SCOPE,,LAB_A,1.0", "fractions"},
        {"E1,RECEIVE,SCOPE,,LAB_A,1000000001", "between 1 and 1000000000"},
        {"E1,RECEIVE,SCOPE,,LAB_A,99999999999999999999", "between 1 and 1000000000"},
        {"E1,RECEIVE,SCOPE,,LAB_A,", "invalid qty"},
        {"E1,RECEIVE,SCOPE,LAB_B,LAB_A,1", "RECEIVE needs"},
        {"E1,RECEIVE,SCOPE,,,1", "RECEIVE needs"},
        {"E1,MOVE,SCOPE,LAB_A,LAB_A,1", "MOVE needs"},
        {"E1,MOVE,SCOPE,,LAB_A,1", "MOVE needs"},
        {"E1,MOVE,SCOPE,LAB_A,,1", "MOVE needs"},
        {"E1,ISSUE,SCOPE,LAB_A,LAB_B,1", "ISSUE needs"},
        {"E1,ISSUE,SCOPE,,,1", "ISSUE needs"},
    };
    for (const auto& c : cases) {
        const std::string journal = header + "E0,RECEIVE,SCOPE,,LAB_A,1\n" + c.record + "\n";
        const std::string message = replay_error(journal, 5);
        require_contains(message, "line 3: ");
        require_contains(message, c.reason);
    }
}

void error_names_event_id() {
    const std::string message = replay_error(header + "E7,RECEIVE,SCOPE,,LAB_A,0\n", 5);
    require_contains(message, "line 2: event E7: invalid qty \"0\"");
}

void counts_physical_lines_with_crlf() {
    const std::string journal =
        "event_id,op,sku,from,to,qty\r\n"
        "E1,RECEIVE,SCOPE,,LAB_A,1\r\n"
        "E2,RECEIVE,SCOPE,,LAB_A,1\r\n"
        "E3,RECEIVE,SCOPE,,LAB_A,1\r\n"
        "E4,RECEIVE,SCOPE,,LAB_A,x\r\n";
    require_contains(replay_error(journal, 5), "line 5: event E4");
}

void accepts_name_and_quantity_limits() {
    const std::string name32(32, 'Z');
    replay_text(header + name32 + ",RECEIVE," + name32 + ",," + name32 + ",1000000000", 1000000000);
    replay_text(header + "E_0,RECEIVE,SKU_9,,W_1,1\n", 5);

    const std::string name33(33, 'Z');
    require_contains(replay_error(header + name33 + ",RECEIVE,SCOPE,,LAB_A,1\n", 5), "invalid event_id");
    require_contains(replay_error(header + "E1,RECEIVE," + name33 + ",,LAB_A,1\n", 5), "invalid sku");
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,," + name33 + ",1\n", 5), "invalid to");
}

void require_entry(const inventory::StockEntry& entry, const std::string& warehouse,
                   const std::string& sku, std::int64_t qty) {
    require(entry.warehouse == warehouse && entry.sku == sku && entry.qty == qty,
            "expected " + warehouse + "/" + sku + "=" + std::to_string(qty) + ", got " + entry.warehouse
                + "/" + entry.sku + "=" + std::to_string(entry.qty));
}

void accepts_exact_limit() {
    const auto report = replay_text(header
                                        + "E1,RECEIVE,SCOPE,,LAB_A,7\n"
                                          "E2,RECEIVE,SCOPE,,LAB_A,3\n"
                                          "E3,RECEIVE,SCOPE,,LAB_B,10\n"
                                          "E4,ISSUE,SCOPE,LAB_A,,4\n"
                                          "E5,MOVE,SCOPE,LAB_B,LAB_A,4\n"
                                          "E6,RECEIVE,METER,,LAB_A,10\n",
                                    10);
    require(report.applied == 6, "expected six applied events");
    require(report.stock.size() == 3, "expected three stock entries");
    require_entry(report.stock[0], "LAB_A", "METER", 10);
    require_entry(report.stock[1], "LAB_A", "SCOPE", 10);
    require_entry(report.stock[2], "LAB_B", "SCOPE", 6);
    require(report.total_units == 26, "expected 26 units");
}

void rejects_receive_over_limit() {
    const std::string message =
        replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,8\nE2,RECEIVE,SCOPE,,LAB_A,3\n", 10);
    require_contains(message, "line 3: event E2");
    require_contains(message, "max_stock is 10");
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,11\n", 10), "line 2: event E1");
}

void rejects_move_over_destination_limit() {
    const std::string message = replay_error(header
                                                 + "E1,RECEIVE,SCOPE,,LAB_A,5\n"
                                                   "E2,RECEIVE,SCOPE,,LAB_B,9\n"
                                                   "E3,MOVE,SCOPE,LAB_A,LAB_B,2\n",
                                             10);
    require_contains(message, "line 4: event E3");
    require_contains(message, "to LAB_B: it already has 9");
}

void rejects_move_beyond_source_stock() {
    const std::string message =
        replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,2\nE2,MOVE,SCOPE,LAB_A,LAB_B,3\n", 10);
    require_contains(message, "line 3: event E2");
    require_contains(message, "from LAB_A: only 2 in stock");
}

void rejects_issue_beyond_stock() {
    const std::string message =
        replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,2\nE2,ISSUE,SCOPE,LAB_A,,3\n", 10);
    require_contains(message, "line 3: event E2");
    require_contains(message, "only 2 in stock");
    require_contains(replay_error(header + "E1,ISSUE,SCOPE,LAB_A,,1\n", 10), "only 0 in stock");
    require_contains(replay_error(header + "E1,RECEIVE,METER,,LAB_A,5\nE2,ISSUE,SCOPE,LAB_A,,1\n", 10),
                     "only 0 in stock");
}

void sorts_by_warehouse_then_sku() {
    const auto report = replay_text(header
                                        + "E1,RECEIVE,SCOPE,,LAB_B,1\n"
                                          "E2,RECEIVE,SCOPE,,LAB_A,2\n"
                                          "E3,RECEIVE,METER,,LAB_A,3\n"
                                          "E4,RECEIVE,_TAG,,LAB_A,4\n"
                                          "E5,RECEIVE,CABLE_2,,LAB_A,5\n"
                                          "E6,RECEIVE,CABLE_10,,LAB_A,6\n"
                                          "E7,RECEIVE,9V,,LAB_A,7\n",
                                    10);
    require(report.stock.size() == 7, "expected seven stock entries");
    require_entry(report.stock[0], "LAB_A", "9V", 7);
    require_entry(report.stock[1], "LAB_A", "CABLE_10", 6);
    require_entry(report.stock[2], "LAB_A", "CABLE_2", 5);
    require_entry(report.stock[3], "LAB_A", "METER", 3);
    require_entry(report.stock[4], "LAB_A", "SCOPE", 2);
    require_entry(report.stock[5], "LAB_A", "_TAG", 4);
    require_entry(report.stock[6], "LAB_B", "SCOPE", 1);
}

void omits_empty_stock() {
    const auto report = replay_text(header
                                        + "E1,RECEIVE,SCOPE,,LAB_A,3\n"
                                          "E2,MOVE,SCOPE,LAB_A,LAB_B,3\n"
                                          "E3,RECEIVE,METER,,LAB_A,1\n"
                                          "E4,ISSUE,METER,LAB_A,,1\n",
                                    10);
    require(report.applied == 4, "expected four applied events");
    require(report.stock.size() == 1, "expected only LAB_B SCOPE");
    require_entry(report.stock[0], "LAB_B", "SCOPE", 3);
    require(report.total_units == 3, "expected three units");
}

void repeats_do_not_apply_twice() {
    std::istringstream journal(
        "event_id,op,sku,from,to,qty\r\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\r\n"
        "E2,ISSUE,SCOPE,LAB_A,,3\r\n"
        "E2,ISSUE,SCOPE,LAB_A,,3");
    const auto report = inventory::replay(journal, {5});
    require(report.applied == 2, "expected two applied events");
    require(report.duplicates == 1, "expected one duplicate");
    require(report.total_units == 1, "expected one unit across all warehouses");
    require(report.stock.size() == 1, "expected one stock entry");
    const auto& entry = report.stock.front();
    require(entry.warehouse == "LAB_A" && entry.sku == "SCOPE" && entry.qty == 1,
            "expected one SCOPE at LAB_A");
}

void repeat_skipped_after_state_change() {
    const auto report = replay_text(header
                                        + "E1,RECEIVE,SCOPE,,LAB_A,5\n"
                                          "E2,ISSUE,SCOPE,LAB_A,,5\n"
                                          "E1,RECEIVE,SCOPE,,LAB_A,5\n"
                                          "E2,ISSUE,SCOPE,LAB_A,,5\n"
                                          "E3,RECEIVE,SCOPE,,LAB_A,10\n"
                                          "E1,RECEIVE,SCOPE,,LAB_A,5\n"
                                          "E3,RECEIVE,SCOPE,,LAB_A,10\n",
                                    10);
    require(report.applied == 3, "expected three applied events");
    require(report.duplicates == 4, "expected four duplicates");
    require(report.stock.size() == 1, "expected one stock entry");
    require_entry(report.stock[0], "LAB_A", "SCOPE", 10);
    require(report.total_units == 10, "expected ten units");
}

void replays_example_journal() {
    const auto report = replay_text(
        "event_id,op,sku,from,to,qty\n"
        "E01,RECEIVE,SCOPE,,LAB_A,6\n"
        "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n"
        "E03,ISSUE,SCOPE,LAB_B,,3\n"
        "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n"
        "E04,RECEIVE,METER,,LAB_A,2\n",
        10);
    require(report.applied == 4 && report.duplicates == 1 && report.total_units == 5,
            "expected applied 4, duplicates 1, total 5");
    require(report.stock.size() == 3, "expected three stock entries");
    require_entry(report.stock[0], "LAB_A", "METER", 2);
    require_entry(report.stock[1], "LAB_A", "SCOPE", 2);
    require_entry(report.stock[2], "LAB_B", "SCOPE", 1);
}

void rejects_example_conflict() {
    const std::string message = replay_error(
        "event_id,op,sku,from,to,qty\n"
        "E01,RECEIVE,SCOPE,,LAB_A,6\n"
        "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n"
        "E02,MOVE,SCOPE,LAB_A,LAB_B,3\n",
        10);
    require_contains(message, "line 4: event E02: conflicts with line 3");
    require_contains(message, "qty \"4\" vs \"3\"");
}

void any_changed_field_is_a_conflict() {
    const std::string start = header + "E0,RECEIVE,SCOPE,,LAB_A,5\nE1,MOVE,SCOPE,LAB_A,LAB_B,2\n";
    const struct {
        const char* repeat;
        const char* field;
    } cases[] = {
        {"E1,ISSUE,SCOPE,LAB_A,,2", "op"},
        {"E1,MOVE,METER,LAB_A,LAB_B,2", "sku"},
        {"E1,MOVE,SCOPE,LAB_C,LAB_B,2", "from"},
        {"E1,MOVE,SCOPE,LAB_A,LAB_C,2", "to"},
        {"E1,MOVE,SCOPE,LAB_A,LAB_B,1", "qty"},
    };
    for (const auto& c : cases) {
        const std::string message = replay_error(start + c.repeat + "\n", 10);
        require_contains(message, "line 4: event E1: conflicts with line 3");
        require_contains(message, std::string("(") + c.field + " ");
    }
}

void conflict_is_checked_before_feasibility() {
    const std::string message =
        replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,5\nE1,RECEIVE,SCOPE,,LAB_A,9\n", 10);
    require_contains(message, "line 3: event E1: conflicts with line 2");
}

void format_is_checked_before_repeat() {
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,5\nE1,RECEIVE,SCOPE,,LAB_A,05\n", 10),
                     "line 3: event E1: invalid qty \"05\"");
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,5\nE1,RECEIVE,SCOPE,,LAB_A,5,\n", 10),
                     "line 3: expected 6 fields");
}

void same_fields_with_new_id_apply_again() {
    const auto report =
        replay_text(header + "E1,RECEIVE,SCOPE,,LAB_A,2\nE2,RECEIVE,SCOPE,,LAB_A,2\n", 10);
    require(report.applied == 2 && report.duplicates == 0, "different IDs are different events");
    require_entry(report.stock[0], "LAB_A", "SCOPE", 4);
}

void total_goes_beyond_32_bits() {
    const auto report = replay_text(header
                                        + "E1,RECEIVE,SCOPE,,LAB_A,1000000000\n"
                                          "E2,RECEIVE,METER,,LAB_A,1000000000\n"
                                          "E3,RECEIVE,SCOPE,,LAB_B,1000000000\n",
                                    1000000000);
    require(report.stock.size() == 3, "expected three stock entries");
    require(report.total_units == 3000000000LL,
            "expected 3000000000 units, got " + std::to_string(report.total_units));
}

const std::string example_journal =
    "event_id,op,sku,from,to,qty\n"
    "E01,RECEIVE,SCOPE,,LAB_A,6\n"
    "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n"
    "E03,ISSUE,SCOPE,LAB_B,,3\n"
    "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n"
    "E04,RECEIVE,METER,,LAB_A,2\n";

const std::string example_report =
    "{\n"
    "  \"applied\": 4,\n"
    "  \"duplicates\": 1,\n"
    "  \"total_units\": 5,\n"
    "  \"stock\": [\n"
    "    {\"warehouse\": \"LAB_A\", \"sku\": \"METER\", \"qty\": 2},\n"
    "    {\"warehouse\": \"LAB_A\", \"sku\": \"SCOPE\", \"qty\": 2},\n"
    "    {\"warehouse\": \"LAB_B\", \"sku\": \"SCOPE\", \"qty\": 1}\n"
    "  ]\n"
    "}\n";

void renders_example_report() {
    const std::string json = inventory::render_json(replay_text(example_journal, 10));
    require(json == example_report, "unexpected JSON:\n" + json);
}

void renders_empty_report() {
    const std::string json = inventory::render_json(replay_text(header, 10));
    require(json == "{\n  \"applied\": 0,\n  \"duplicates\": 0,\n  \"total_units\": 0,\n  \"stock\": []\n}\n",
            "unexpected JSON:\n" + json);
}

void json_is_deterministic() {
    const std::string journal = header
                                + "E1,RECEIVE,SCOPE,,LAB_B,1000000000\n"
                                  "E2,RECEIVE,METER,,LAB_A,1000000000\n"
                                  "E3,RECEIVE,SCOPE,,LAB_A,1000000000\n";
    const std::string first = inventory::render_json(replay_text(journal, 1000000000));
    const std::string second = inventory::render_json(replay_text(journal, 1000000000));
    require(first == second, "same journal should give the same bytes");
    require_contains(first, "\"total_units\": 3000000000,");
    require(first.find("LAB_A\", \"sku\": \"METER") < first.find("LAB_A\", \"sku\": \"SCOPE")
                && first.find("LAB_A\", \"sku\": \"SCOPE") < first.find("LAB_B"),
            "stock should stay sorted in JSON");
}

void json_escapes_strings() {
    inventory::Report report;
    report.applied = 1;
    report.total_units = 1;
    report.stock.push_back({"A\"B", "C\\D\n", 1});
    require_contains(inventory::render_json(report),
                     "{\"warehouse\": \"A\\\"B\", \"sku\": \"C\\\\D\\u000a\", \"qty\": 1}");
}

namespace fs = std::filesystem;

class TempDir {
public:
    TempDir() {
        std::random_device device;
        for (int attempt = 0; attempt < 100; ++attempt) {
            path_ = fs::temp_directory_path() / ("inventory-tests-" + std::to_string(device()));
            if (fs::create_directory(path_)) {
                return;
            }
        }
        throw std::runtime_error("cannot create a temporary directory");
    }

    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    fs::path operator/(const char* name) const {
        return path_ / name;
    }

    const fs::path& path() const {
        return path_;
    }

private:
    fs::path path_;
};

std::string path_text(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

void write_file(const fs::path& path, const std::string& content) {
    std::ofstream output(path, std::ios::binary);
    output << content;
    output.close();
    require(!output.fail(), "cannot write " + path_text(path));
}

class RecordingPublisher : public inventory::ReportPublisher {
public:
    void publish(const fs::path& destination, std::string_view json) override {
        ++calls;
        last_destination = destination;
        last_json = std::string(json);
    }

    int calls = 0;
    fs::path last_destination;
    std::string last_json;
};

class FailingPublisher : public inventory::ReportPublisher {
public:
    void publish(const fs::path&, std::string_view) override {
        ++calls;
        throw std::runtime_error("disk is full");
    }

    int calls = 0;
};

void publisher_called_once_for_valid_journal() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    RecordingPublisher publisher;
    std::ostringstream errors;
    const int code = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                                   dir / "report.json", publisher, errors);
    require(code == 0, "expected exit code 0, diagnostics: " + errors.str());
    require(errors.str().empty(), "expected no diagnostics, got " + errors.str());
    require(publisher.calls == 1, "publisher should be called exactly once");
    require(publisher.last_destination == dir / "report.json", "publisher got a wrong destination");
    require(publisher.last_json == example_report, "publisher got unexpected JSON:\n" + publisher.last_json);
}

void publisher_not_called_for_bad_journal() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal + "E05,ISSUE,METER,LAB_A,,3\n");
    RecordingPublisher publisher;
    std::ostringstream errors;
    const int code = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                                   dir / "report.json", publisher, errors);
    require(code == 1, "expected exit code 1");
    require(publisher.calls == 0, "publisher must not be called for a bad journal");
    require_contains(errors.str(), path_text(dir / "events.csv") + ": line 7: event E05");
}

void publisher_not_called_for_bad_config() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10, \"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    RecordingPublisher publisher;
    std::ostringstream errors;
    const int code = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                                   dir / "report.json", publisher, errors);
    require(code == 1, "expected exit code 1");
    require(publisher.calls == 0, "publisher must not be called for a bad config");
    require_contains(errors.str(), path_text(dir / "config.json") + ": duplicate field");
}

void publisher_failure_is_reported() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    FailingPublisher publisher;
    std::ostringstream errors;
    const int code = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                                   dir / "report.json", publisher, errors);
    require(code == 1, "expected exit code 1 when publishing fails");
    require(publisher.calls == 1, "publisher should be tried once");
    require_contains(errors.str(), path_text(dir / "report.json") + ": disk is full");
}

std::string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    require(static_cast<bool>(input), "cannot read " + path_text(path));
    return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
}

std::string file_names(const fs::path& dir) {
    std::vector<std::string> names;
    for (const auto& entry : fs::directory_iterator(dir)) {
        names.push_back(path_text(entry.path().filename()));
    }
    std::sort(names.begin(), names.end());
    std::string joined;
    for (const auto& name : names) {
        joined += name + " ";
    }
    return joined;
}

struct RunResult {
    int code;
    std::string errors;
};

RunResult run_files(const TempDir& dir, const char* report_name = "report.json") {
    std::ostringstream errors;
    const int code = inventory::run(dir / "config.json", dir / "events.csv", dir / report_name, errors);
    return {code, errors.str()};
}

void replaces_old_report() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    write_file(dir / "report.json", "{\"applied\": 99}\n");
    const RunResult result = run_files(dir);
    require(result.code == 0, "expected exit code 0, diagnostics: " + result.errors);
    require(read_file(dir / "report.json") == example_report, "old report should be replaced");
    require(file_names(dir.path()) == "config.json events.csv report.json ",
            "unexpected files left: " + file_names(dir.path()));
}

void creates_report_from_crlf_inputs() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\r\n");
    std::string journal;
    for (const char c : example_journal) {
        journal += c == '\n' ? std::string("\r\n") : std::string(1, c);
    }
    write_file(dir / "events.csv", journal);
    const RunResult result = run_files(dir);
    require(result.code == 0, "expected exit code 0, diagnostics: " + result.errors);
    require(read_file(dir / "report.json") == example_report, "unexpected report");
}

void missing_input_file_is_reported() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    const RunResult no_events = run_files(dir);
    require(no_events.code == 1, "expected exit code 1 for a missing journal");
    require_contains(no_events.errors, path_text(dir / "events.csv") + ": cannot open");
    require(!fs::exists(dir / "report.json"), "report must not be created");

    fs::remove(dir / "config.json");
    write_file(dir / "events.csv", example_journal);
    write_file(dir / "report.json", "old\n");
    const RunResult no_config = run_files(dir);
    require(no_config.code == 1, "expected exit code 1 for a missing config");
    require_contains(no_config.errors, path_text(dir / "config.json") + ": cannot open");
    require(read_file(dir / "report.json") == "old\n", "old report must stay unchanged");
}

void error_in_last_line_keeps_old_report() {
    TempDir dir;
    const std::string old_report = "{\"applied\": 99}\r\n\t\"kept\" \xC2\xA0" "bytes";
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal + "E05,MOVE,SCOPE,LAB_A,LAB_B,9");
    write_file(dir / "report.json", old_report);
    const RunResult result = run_files(dir);
    require(result.code == 1, "expected exit code 1");
    require_contains(result.errors, path_text(dir / "events.csv") + ": line 7: event E05");
    require(read_file(dir / "report.json") == old_report, "old report must stay byte-identical");
    require(file_names(dir.path()) == "config.json events.csv report.json ",
            "unexpected files left: " + file_names(dir.path()));
}

void error_in_last_line_creates_no_report() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal + "E05,RECEIVE,SCOPE,,LAB_A,x\n");
    const RunResult result = run_files(dir);
    require(result.code == 1, "expected exit code 1");
    require_contains(result.errors, "line 7: event E05: invalid qty");
    require(file_names(dir.path()) == "config.json events.csv ",
            "unexpected files left: " + file_names(dir.path()));
}

void failed_rename_cleans_up() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    fs::create_directory(dir / "report.json");
    write_file(dir / "report.json" / "inside.txt", "keep me\n");
    const RunResult result = run_files(dir);
    require(result.code == 1, "expected exit code 1 when the report path is a directory");
    require_contains(result.errors, path_text(dir / "report.json") + ": ");
    require(read_file(dir / "report.json" / "inside.txt") == "keep me\n", "directory must stay intact");
    require(file_names(dir.path()) == "config.json events.csv report.json ",
            "temporary file must be removed: " + file_names(dir.path()));
}

void missing_report_directory_is_reported() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    const RunResult result = run_files(dir, "no_such_dir/report.json");
    require(result.code == 1, "expected exit code 1");
    require_contains(result.errors, "cannot create temporary file");
    require(!fs::exists(dir / "no_such_dir"), "directory must not be created");
}

void handles_fifty_thousand_events() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 1000000000}\n");
    std::string journal = header;
    for (int i = 0; i < 50000; ++i) {
        const std::string id = "E" + std::to_string(i);
        const std::string sku = "SKU_" + std::to_string((i / 2) % 100);
        journal += i % 2 == 0 ? id + ",RECEIVE," + sku + ",,LAB_A,3\n" : id + ",MOVE," + sku + ",LAB_A,LAB_B,1\n";
    }
    write_file(dir / "events.csv", journal);
    const RunResult result = run_files(dir);
    require(result.code == 0, "expected exit code 0, diagnostics: " + result.errors);
    const std::string report = read_file(dir / "report.json");
    require_contains(report, "\"applied\": 50000,");
    require_contains(report, "\"total_units\": 75000,");
}

void bare_carriage_return_is_not_a_line_end() {
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,1\r", 5),
                     "line 2: event E1: invalid qty \"1\\x0d\"");
    require_contains(replay_error("event_id,op,sku,from,to,qty\r", 5), "line 1");
    const auto report = replay_text("event_id,op,sku,from,to,qty\r\nE1,RECEIVE,SCOPE,,LAB_A,1", 5);
    require(report.applied == 1, "CRLF journal without a final newline should be valid");
}

void diagnostics_escape_control_bytes() {
    require_contains(replay_error(header + "E1,RECEIVE,SCOPE,,LAB_A,1\t\n", 5), "invalid qty \"1\\x09\"");
}

void directory_as_input_is_reported() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    fs::create_directory(dir / "events.csv");
    const RunResult result = run_files(dir);
    require(result.code == 1, "expected exit code 1 for a directory instead of a journal");
    require_contains(result.errors, path_text(dir / "events.csv") + ": is a directory");
    require(!fs::exists(dir / "report.json"), "report must not be created");
}

void foreign_temporary_file_is_left_alone() {
    TempDir dir;
    write_file(dir / "config.json", "{\"max_stock\": 10}\n");
    write_file(dir / "events.csv", example_journal);
    write_file(dir / "report.json.tmp-foreign", "not mine\n");
    require(run_files(dir).code == 0, "expected a successful run");
    write_file(dir / "events.csv", example_journal + "E05,ISSUE,METER,LAB_A,,3\n");
    require(run_files(dir).code == 1, "expected a failed run");
    require(read_file(dir / "report.json.tmp-foreign") == "not mine\n", "foreign file must stay untouched");
    require(read_file(dir / "report.json") == example_report, "report from the first run must stay");
    require(file_names(dir.path()) == "config.json events.csv report.json report.json.tmp-foreign ",
            "unexpected files: " + file_names(dir.path()));
}

}  // namespace

int main() {
    const struct Test {
        const char* name;
        void (*run)();
    } tests[] = {
        {"configuration accepts whitespace", accepts_config_with_whitespace},
        {"configuration accepts bounds and CRLF", accepts_config_bounds_and_crlf},
        {"configuration rejects invalid input", rejects_invalid_config},
        {"configuration errors name the problem", config_errors_name_the_problem},
        {"header-only journal is valid", accepts_header_only_journal},
        {"bad header is reported on line 1", rejects_bad_header},
        {"empty lines are rejected", rejects_empty_lines},
        {"malformed records are rejected with line number", rejects_malformed_records},
        {"record errors name the event id", error_names_event_id},
        {"line numbers count physical CRLF lines", counts_physical_lines_with_crlf},
        {"names up to 32 chars and qty up to 1e9", accepts_name_and_quantity_limits},
        {"stock may reach exactly max_stock", accepts_exact_limit},
        {"RECEIVE over max_stock is rejected", rejects_receive_over_limit},
        {"MOVE over destination limit is rejected", rejects_move_over_destination_limit},
        {"MOVE beyond source stock is rejected", rejects_move_beyond_source_stock},
        {"ISSUE beyond stock is rejected", rejects_issue_beyond_stock},
        {"stock sorted by warehouse then SKU", sorts_by_warehouse_then_sku},
        {"zero stock is left out of the report", omits_empty_stock},
        {"repeated events applied once", repeats_do_not_apply_twice},
        {"repeat is skipped after state change", repeat_skipped_after_state_change},
        {"example journal gives expected stock", replays_example_journal},
        {"example conflict is rejected with ID and line", rejects_example_conflict},
        {"any changed field makes a conflict", any_changed_field_is_a_conflict},
        {"conflict is checked before feasibility", conflict_is_checked_before_feasibility},
        {"format is checked before repeat", format_is_checked_before_repeat},
        {"same fields with a new ID apply again", same_fields_with_new_id_apply_again},
        {"total of three billions fits in 64 bits", total_goes_beyond_32_bits},
        {"example report matches expected.json", renders_example_report},
        {"empty report has an empty stock list", renders_empty_report},
        {"JSON bytes are deterministic", json_is_deterministic},
        {"JSON strings are escaped", json_escapes_strings},
        {"publisher called once for a valid journal", publisher_called_once_for_valid_journal},
        {"publisher not called for a bad journal", publisher_not_called_for_bad_journal},
        {"publisher not called for a bad config", publisher_not_called_for_bad_config},
        {"publisher failure gives exit 1 and a diagnostic", publisher_failure_is_reported},
        {"file: old report is replaced", replaces_old_report},
        {"file: CRLF inputs give the same report", creates_report_from_crlf_inputs},
        {"file: missing input is reported", missing_input_file_is_reported},
        {"file: error in last line keeps old report", error_in_last_line_keeps_old_report},
        {"file: error in last line creates no report", error_in_last_line_creates_no_report},
        {"file: failed rename removes temporary file", failed_rename_cleans_up},
        {"file: missing report directory is reported", missing_report_directory_is_reported},
        {"file: 50000 events", handles_fifty_thousand_events},
        {"bare CR without LF is not a line end", bare_carriage_return_is_not_a_line_end},
        {"diagnostics escape control bytes", diagnostics_escape_control_bytes},
        {"file: directory as input is reported", directory_as_input_is_reported},
        {"file: foreign temporary file is left alone", foreign_temporary_file_is_left_alone},
    };
    int failed = 0;
    for (const auto& test : tests) {
        try {
            test.run();
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "FAIL " << test.name << ": " << error.what() << '\n';
        }
    }
    const int total = static_cast<int>(sizeof(tests) / sizeof(tests[0]));
    std::cout << (total - failed) << "/" << total << " tests passed\n";
    return failed == 0 ? 0 : 1;
}
