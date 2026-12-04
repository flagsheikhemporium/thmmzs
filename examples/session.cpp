// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "marketreplay/session.hpp"

#include <iostream>

int main() {
    using namespace marketreplay;
    Session session;
    const auto posted = session.process(1, 101, Order{1, Side::sell, 100, 10});
    const auto filled = session.process(2, 102, Order{2, Side::buy, 100, 4});
    const auto cancel = session.process(3, 103, Cancel{1});
    const auto retry = session.process(4, 103, Cancel{1});
    const auto again = session.process(5, 104, Cancel{1});

    std::cout << "Posted: " << posted.result.remaining
              << "\nFilled: " << filled.new_trades().front().quantity
              << "\nCancelled: " << cancel.newly_cancelled()
              << "\nRetry: original=" << retry.result.cancelled
              << ", newly cancelled=" << retry.newly_cancelled()
              << "\nNew cancel: "
              << (again.result.outcome == Outcome::already_cancelled ? "already cancelled" : "unexpected")
              << "\nRemaining: " << session.status(1).value().remaining() << '\n';
}
