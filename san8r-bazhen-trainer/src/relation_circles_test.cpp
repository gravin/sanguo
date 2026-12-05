#include "relation_circles.hpp"

#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::vector<std::size_t> reach(
    const bazhen::CircleAdjacency& graph, std::size_t seed,
    const std::vector<std::size_t>& allowed) {
    auto members = bazhen::expand_relation_circle(graph, {seed}, [&](std::size_t index) {
        return std::find(allowed.begin(), allowed.end(), index) != allowed.end();
    });
    std::sort(members.begin(), members.end());
    return members;
}

void test_parent_directions() {
    auto graph = bazhen::build_circle_summons(2, {}, {{0, 1}});
    check(graph == bazhen::CircleAdjacency{{1}, {0}}, "lone parent and child must be bidirectional");

    graph = bazhen::build_circle_summons(3, {}, {{0, 1}, {0, 2}});
    check(graph == bazhen::CircleAdjacency{{1, 2}, {}, {}},
          "multiple children must not summon their parent or siblings");

    // 三种非亲子关系均作为独立原始peer边输入，不依赖显示层最强关系。
    graph = bazhen::build_circle_summons(3, {{0, 2}}, {{0, 1}});
    check(reach(graph, 1, {0, 1, 2}) == std::vector<std::size_t>{1},
          "parent with oath/affinity/spouse cannot be summoned through a child");
    check(reach(graph, 0, {0, 1, 2}) == std::vector<std::size_t>({0, 1, 2}),
          "parent still summons its child and peers");

    // 父亲0有两个子女，母亲1仅有子女2；必须分别判定。
    graph = bazhen::build_circle_summons(4, {}, {{0, 2}, {0, 3}, {1, 2}});
    check(reach(graph, 2, {0, 1, 2, 3}) == std::vector<std::size_t>({1, 2}),
          "child may summon eligible mother but not ineligible father");

    graph = bazhen::build_circle_summons(4, {}, {{0, 1}, {0, 3}, {1, 2}});
    check(reach(graph, 2, {0, 1, 2, 3}) == std::vector<std::size_t>({1, 2}),
          "recursive summoning must not reverse an ineligible grandparent edge");

    // 亲子边不能反向，但若另有独立金兰/相生/配偶，仍允许沿该关系双向召唤。
    graph = bazhen::build_circle_summons(3, {{0, 1}}, {{0, 1}, {0, 2}});
    check(reach(graph, 1, {0, 1, 2}) == std::vector<std::size_t>({0, 1, 2}),
          "raw peer relationship must survive overlapping parent-child display type");

    graph = bazhen::build_circle_summons(2, {}, {{0, 1}, {0, 1}, {0, 0}, {8, 1}});
    check(graph == bazhen::CircleAdjacency{{1}, {0}},
          "duplicate parent records must count distinct children only");
    check(bazhen::build_circle_summons(0, {}, {}).empty(), "empty snapshot");
}

void test_scope_and_consumption() {
    auto graph = bazhen::build_circle_summons(3, {}, {{0, 1}, {0, 2}});
    check(reach(graph, 1, {0, 1}) == std::vector<std::size_t>{1},
          "hiding or assigning another child must not change parent direction");
    auto circles = bazhen::form_relation_circles(graph, {1, 0});
    check(circles == std::vector<std::vector<std::size_t>>{{0, 1}},
          "singleton tried first must remain available to a later parent");

    graph = bazhen::build_circle_summons(3, {{0, 2}}, {{0, 1}});
    check(reach(graph, 1, {0, 1}) == std::vector<std::size_t>{1},
          "hidden peer must still prevent reverse parent summoning");

    graph = bazhen::build_circle_summons(3, {{0, 1}, {1, 2}}, {});
    check(reach(graph, 0, {0, 2}) == std::vector<std::size_t>{0},
          "filtered or assigned officer cannot act as a bridge");
    check(bazhen::form_relation_circles(graph, {0, 2}).empty(),
          "filtered circles must be rebuilt, not trimmed from original circles");
    check(bazhen::form_relation_circles(graph, {}).empty(), "empty candidate scope");

    graph = bazhen::build_circle_summons(4, {{1, 3}}, {{0, 1}, {0, 2}});
    circles = bazhen::form_relation_circles(graph, {3, 1, 0, 2});
    check(circles == std::vector<std::vector<std::size_t>>{{3, 1}, {0, 2}},
          "later parent must not steal child from a confirmed circle");
    circles = bazhen::form_relation_circles(graph, {0, 3, 1, 2});
    check(circles.size() == 1 && circles.front().size() == 4,
          "parent started first may recruit unclaimed child and child's peers");

    // 第1步：本城多个已有成员均为起点；其他城市的人不加入也不中转。
    const std::vector<int> assigned_city{0, 1, -1, 0};
    auto city = bazhen::expand_relation_circle(graph, {0, 3, 0, 1}, [&](std::size_t index) {
        return assigned_city[index] == 0 || assigned_city[index] < 0;
    });
    std::sort(city.begin(), city.end());
    check(city == std::vector<std::size_t>({0, 2, 3}),
          "multi-seed city expansion must keep other cities' officers fixed");
}

void test_core_priority() {
    struct Officer {
        int id;
        std::size_t relation_count;
        int leadership, martial, intelligence, politics, charisma;
    };
    const std::vector<Officer> officers{
        {1, 1, 100, 100, 100, 100, 100},
        {3, 2, 10, 10, 10, 10, 10},
        {2, 2, 10, 10, 10, 10, 10},
        {4, 2, 10, 10, 10, 10, 11}};
    std::vector<std::size_t> order{0, 1, 2, 3};
    std::sort(order.begin(), order.end(), [&](auto left, auto right) {
        return bazhen::circle_core_before(officers[left], officers[right]);
    });
    check(order == std::vector<std::size_t>({3, 2, 1, 0}),
          "core order is relation count, all five stats, then stable ID");
}

// 独立的矩阵闭包参考实现：验证随机有向图的范围、递归和先到先占结果。
void test_random_reference() {
    std::mt19937 random(20260906);
    for (int trial = 0; trial < 600; ++trial) {
        const std::size_t count = 1 + random() % 9;
        std::vector<bazhen::CircleEdge> peers, parents;
        std::vector<std::vector<bool>> peer(count, std::vector<bool>(count));
        std::vector<std::vector<bool>> child(count, std::vector<bool>(count));
        for (std::size_t left = 0; left < count; ++left) {
            for (std::size_t right = 0; right < count; ++right) {
                if (left != right && random() % 10 == 0) {
                    peers.emplace_back(left, right);
                    peer[left][right] = peer[right][left] = true;
                }
                if (left != right && random() % 8 == 0) {
                    parents.emplace_back(left, right);
                    child[left][right] = true;
                }
            }
        }
        auto expected_graph = peer;
        for (std::size_t parent = 0; parent < count; ++parent) {
            const bool reverse = std::count(child[parent].begin(), child[parent].end(), true) == 1 &&
                                 std::count(peer[parent].begin(), peer[parent].end(), true) == 0;
            for (std::size_t index = 0; index < count; ++index) {
                if (child[parent][index]) {
                    expected_graph[parent][index] = true;
                    if (reverse) {
                        expected_graph[index][parent] = true;
                    }
                }
            }
        }
        const auto graph = bazhen::build_circle_summons(count, peers, parents);
        for (std::size_t left = 0; left < count; ++left) {
            for (std::size_t right = 0; right < count; ++right) {
                check(std::binary_search(graph[left].begin(), graph[left].end(), right) ==
                          expected_graph[left][right], "random direction graph mismatch");
            }
        }
        std::vector<std::size_t> order(count);
        std::iota(order.begin(), order.end(), 0);
        std::shuffle(order.begin(), order.end(), random);
        order.resize(random() % (count + 1));
        std::vector<bool> available(count, false);
        for (const auto index : order) {
            available[index] = true;
        }
        std::vector<std::vector<std::size_t>> expected;
        for (const auto seed : order) {
            if (!available[seed]) {
                continue;
            }
            std::vector<std::vector<bool>> closure(count, std::vector<bool>(count));
            for (std::size_t left = 0; left < count; ++left) {
                for (std::size_t right = 0; right < count; ++right) {
                    closure[left][right] = available[left] && available[right] &&
                                          (left == right || expected_graph[left][right]);
                }
            }
            for (std::size_t mid = 0; mid < count; ++mid) {
                for (std::size_t left = 0; left < count; ++left) {
                    for (std::size_t right = 0; right < count; ++right) {
                        closure[left][right] = closure[left][right] ||
                                              (closure[left][mid] && closure[mid][right]);
                    }
                }
            }
            std::vector<std::size_t> members;
            for (std::size_t index = 0; index < count; ++index) {
                if (closure[seed][index]) {
                    members.push_back(index);
                }
            }
            if (members.size() >= 2) {
                for (const auto index : members) {
                    available[index] = false;
                }
                expected.push_back(members);
            }
        }
        auto actual = bazhen::form_relation_circles(graph, order);
        for (auto& members : actual) {
            std::sort(members.begin(), members.end());
        }
        check(actual == expected, "random directed circles differ from matrix reference");
    }
}

} // namespace

int main() {
    try {
        test_parent_directions();
        test_scope_and_consumption();
        test_core_priority();
        test_random_reference();
        std::cout << "PASS directed circles: parent rules, scope, no stealing, priorities, 600 random cases\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
