#include "demand_render.hpp"

#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void drain(bazhen::DemandRender& policy) {
    int frames = 0;
    while (std::isfinite(policy.deadline())) {
        policy.rendered(policy.deadline(), false, false);
        check(++frames < 20, "idle must not keep producing frames");
    }
}
}

int main() {
    try {
        using bazhen::DemandRender;
        DemandRender policy;
        drain(policy);
        check(std::isinf(policy.deadline()), "startup must settle to message-only waiting");
        policy.request(1000.0, true);
        check(policy.deadline() <= 1000.0, "input must wake after a long idle");
        policy.rendered(1000.0, false, false);
        drain(policy);
        check(std::isinf(policy.deadline()), "hover probes must be finite, not perpetual");

        policy.request(2000.0);
        policy.rendered(2000.0, true, false);
        check(policy.deadline() >= 2000.0 + DemandRender::frame_interval,
              "active rendering must remain capped at 30fps");
        drain(policy);
        policy.rendered(3000.0, false, true);
        check(policy.deadline() == 3000.25, "text cursor must blink without running at 30fps");
        check(std::isinf(policy.deadline(false)), "hidden/minimized window must never render");
        check(std::min(policy.deadline(false), 3000.1) == 3000.1,
              "maintenance deadline must remain independent of hidden rendering");
        policy.rendered(3000.25, false, false);
        check(std::isinf(policy.deadline()), "leaving text input must stop timed frames");
        check(DemandRender::wait_milliseconds(1.0, DemandRender::idle) == 0xffffffffU &&
                  DemandRender::wait_milliseconds(1.0, 1.0001) == 1 &&
                  DemandRender::wait_milliseconds(2.0, 1.0) == 0,
              "message wait must handle infinity and round tiny delays up instead of busy-spinning");
        std::cout << "PASS demand render: idle sleep, bounded hover, input cap, caret, hidden maintenance\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL demand render: " << error.what() << '\n';
        return 1;
    }
}
