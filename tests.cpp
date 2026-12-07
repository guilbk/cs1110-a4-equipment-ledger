#include "inventory.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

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
        {"repeated events applied once", repeats_do_not_apply_twice},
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
