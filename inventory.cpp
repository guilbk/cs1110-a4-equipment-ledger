#include "inventory.hpp"

#include <ostream>
#include <stdexcept>

namespace inventory {

Config read_config(std::istream&) {
    // TODO: Validate the JSON configuration and read max_stock.
    throw std::runtime_error("read_config is not implemented");
}

Report replay(std::istream&, const Config&) {
    // TODO: Parse the journal, apply operations and return the inventory snapshot.
    throw std::runtime_error("replay is not implemented");
}

std::string render_json(const Report&) {
    // TODO: Serialize the report in a deterministic format.
    throw std::runtime_error("render_json is not implemented");
}

int run_with_publisher(const std::filesystem::path&,
                       const std::filesystem::path&,
                       const std::filesystem::path&,
                       ReportPublisher&,
                       std::ostream& errors) {
    // TODO: Validate inputs and call the publisher once with the final report.
    errors << "inventory: processing is not implemented\n";
    return 1;
}

int run(const std::filesystem::path&,
        const std::filesystem::path&,
        const std::filesystem::path&,
        std::ostream& errors) {
    // TODO: Implement the file publisher and call run_with_publisher.
    errors << "inventory: processing is not implemented\n";
    return 1;
}

}  // namespace inventory
