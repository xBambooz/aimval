#pragma once

#include <algorithm>
#include <cstdint>
#include <future>
#include <thread>
#include <utility>
#include <vector>

namespace av::sim {

// Below this many triangles a BVH subtree builds faster on the calling thread.
constexpr std::size_t parallelSubtree = 65536;

// Builds both halves of a BVH node at once and appends them in the order a serial build writes
// them. Each half gets an empty node list. Returns the index of the right half.
template<class Node>
std::uint32_t build_halves(std::vector<Node>& nodes, auto&& left, auto&& right)
{
    std::vector<Node> leftNodes, rightNodes;
    auto job = std::async(std::launch::async, [&] { left(leftNodes); });
    right(rightNodes);
    job.get();
    const auto append = [&](const std::vector<Node>& half) {
        const auto base = static_cast<std::uint32_t>(nodes.size());
        for (auto node : half) {
            if (node.right != 0) node.right += base;
            nodes.push_back(node);
        }
        return base;
    };
    append(leftNodes);
    return append(rightNodes);
}

// Runs each(i, output) for every index on several threads. The outputs join in index order.
template<class T>
void collect_parallel(std::size_t count, std::vector<T>& output, const auto& each)
{
    const std::size_t jobs = std::clamp<std::size_t>(
        std::min<std::size_t>(count / 8192, std::thread::hardware_concurrency() / 2), 1, 16);
    std::vector<std::vector<T>> parts(jobs);
    const auto run = [&](std::size_t job) {
        for (auto i = count * job / jobs; i < count * (job + 1) / jobs; ++i) each(i, parts[job]);
    };
    std::vector<std::future<void>> pending;
    for (std::size_t job = 1; job < jobs; ++job) {
        pending.push_back(std::async(std::launch::async, run, job));
    }
    run(0);
    for (auto& job : pending) job.get();
    for (const auto& part : parts) output.insert(output.end(), part.begin(), part.end());
}

}
