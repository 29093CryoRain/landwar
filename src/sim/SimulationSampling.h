#pragma once

#include <cstdint>
#include <utility>

namespace lw {

template <typename State>
struct SimulationSample {
    State state;
    std::uint64_t ticks = 0;
};

// 一次调用推进局部状态。advanceTick 接收局部状态和从 0 开始的模拟 tick，
// 返回是否继续。规则适配器只读取正式世界，采样中的变化由 State 持有。
template <typename State, typename AdvanceTick>
SimulationSample<State> sampleSimulation(State initial, std::uint64_t maxTicks,
                                         AdvanceTick&& advanceTick) {
    SimulationSample<State> sample{std::move(initial)};
    while (sample.ticks < maxTicks) {
        if (!advanceTick(sample.state, sample.ticks++)) break;
    }
    return sample;
}

}  // namespace lw
