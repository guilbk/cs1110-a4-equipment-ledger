#include "inventory.hpp"

#include <exception>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void accepts_config_with_whitespace() {
    std::istringstream input("{\n  \"max_stock\" : 5\n}\n");
    require(inventory::read_config(input).max_stock == 5, "max_stock should be 5");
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

// TODO: Add unit tests, file tests and a test double for ReportPublisher.

}  // namespace

int main() {
    const struct Test {
        const char* name;
        void (*run)();
    } tests[] = {
        {"configuration accepts whitespace", accepts_config_with_whitespace},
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
    return failed == 0 ? 0 : 1;
}
