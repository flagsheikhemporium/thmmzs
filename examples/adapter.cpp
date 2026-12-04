// free signals: https://194-242-56-10.sslip.io/m/gh
#include "reader.hpp"

#include <iostream>
#include <sstream>

using namespace marketreplay::cli;

// Minimal resettable adapter. Every process starts one empty, in-memory
// session. Only protocol frames go to stdout, diagnostics go to stderr.
int main() try {
    std::string line;
    if (!std::getline(std::cin, line)) return 2;
    auto hello = Json::parse(line);
    auto mode = hello.at("mode").get<std::string>();
    if (hello.at("type") != "hello" || hello.at("protocol") != "1" ||
        (mode != "full" && mode != "aggregate" && mode != "trades"))
        return 2;
    std::istringstream input(hello.at("header").dump() + '\n');
    LogReader reader(input);
    auto engine = marketreplay::make_indexed();
    engine->reset();
    std::cout << Json{{"type", "ready"},
                      {"protocol", "1"},
                      {"reset", true},
                      {"format", "1"},
                      {"rules", marketreplay::Session::rules_version},
                      {"durable", false},
                      {"modes", {"full", "trades", "aggregate"}}}
                     .dump()
              << std::endl;

    while (std::getline(std::cin, line)) {
        auto batch = Json::parse(line);
        const auto& rows = batch.at("events");
        if (batch.at("type") != "batch" || !rows.is_array() || rows.empty() || rows.size() > 64)
            return 2;
        // Refill the stream without resetting the reader's sequence/time checks.
        std::string commands;
        for (const auto& row : rows) commands += row.dump() + '\n';
        input.clear();
        input.str(commands);
        auto items = Json::array();
        while (auto event = reader.next())
            items.push_back(
                {{"seq", event->row.at("seq")}, {"view", observe(*engine, *event, mode)}});
        std::cout << Json{{"type", "applied"}, {"items", std::move(items)}}.dump() << std::endl;
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "adapter: " << error.what() << '\n';
    return 2;
}
