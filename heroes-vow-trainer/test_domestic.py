"""Offline regression tests, no live process needed."""
import itertools
import unittest
from dataclasses import replace
from types import SimpleNamespace
from unittest.mock import patch

from domestic import CityAttack, Domestic
from domestic_plan import District, Worker, construction, dispatch, formation_budget, matching, posts_for, recruitment_shortages
from housing import House, Placement, Resident, assignments, residential
from remote import RemoteRoutine


def city(order=480, funds=10000, grain=30000):
    return SimpleNamespace(values={"资金": funds, "治安": order, "军粮": grain})


def troop(n, gap=5000, owner="", trained=False):
    return SimpleNamespace(address=n, identifier=n, kind="步兵", strength=10000-gap, capacity=10000,
                           needs_training=bool(gap or not trained), officer_id=owner,
                           experience=40, experience_limit=100, morale=60, morale_limit=100)


class Planning(unittest.TestCase):
    def setUp(self):
        self.workers = [Worker(str(i), str(i), i, 0, (75,)*6, (2,)*24) for i in range(4)]
        self.troops = [troop(i) for i in range(1, 5)]
        self.d = District(10, "甲", "", 1, (0, 0), (100, 100), (), (), ((110, 4, True), (111, 1, True)))
        base = dict(availableType=0, banAI=0, costTechPoint=0, costStrategyPoint=0, costItemNum=0,
                    needBuilding="", baseBuilding="", materialPrice="0/0", cityLimit="1/1/1/1",
                    cost=500, length=1, width=1, needStreet="1", description="增加治安。")
        self.rows = {"JZ40004": base, "JZ20001": dict(base, length=2, width=2, foodIncome=3000)}

    def test_optimum(self):
        cost = [[-2, -5, -9, -2], [-2, -3, -7, -1], [-8, -8, -1, 0]]
        result = matching(cost)
        self.assertEqual(len(result), len(cost))
        self.assertEqual(sum(cost[i][j] for i, j in result),
                         min(sum(cost[i][j] for i, j in enumerate(order))
                             for order in itertools.permutations(range(4), 3)))

    def test_security_and_research(self):
        self.workers[1] = replace(self.workers[1], blocked="家族研发", attrs=(200,)*6)
        plan = dispatch(self.workers, posts_for(city(), self.workers, self.troops, []))
        self.assertNotIn("1", plan)
        self.assertEqual(sorted(p.job for p in plan.values()), [2, 2, 3])
        self.assertEqual(len(set(p.address for p in plan.values())), 3)

    def test_shortage_retains_recruiter(self):
        posts = posts_for(city(grain=10), self.workers, self.troops, [self.d])
        self.assertEqual([p.skill for p in posts[:6]], ["治安", "征兵", "征兵", "征兵", "征兵", "农业"])

    def test_training_and_protected_command(self):
        troops = [troop(1, 0), troop(2, 0, trained=True), troop(3, owner="主角")]
        posts = posts_for(city(1000), self.workers, troops, [])
        self.assertEqual([(p.address, p.skill) for p in posts if p.job == 2], [(1, "训练")])

    def test_recruitment_shortages_clear_independently(self):
        reserve, grain = formation_budget([troop(1, gap=214), *(troop(n, gap=0) for n in (2, 3, 4))], 10000)
        self.assertEqual((reserve, grain), (2510, 25000))
        self.assertEqual(recruitment_shortages(city(funds=2619, grain=0), reserve + 1000, grain),
                         ("缺钱 · 缺粮", "城内资金 2,619，需 3,510，差 891，城内军粮 0，需 25,000，差 25,000"))
        self.assertEqual(recruitment_shortages(city(funds=3510, grain=0), reserve + 1000, grain)[0], "缺粮")
        self.assertEqual(recruitment_shortages(city(funds=2619, grain=25000), reserve + 1000, grain)[0], "缺钱")
        self.assertEqual(recruitment_shortages(city(funds=3510, grain=25000), reserve + 1000, grain), ("", ""))

    def test_incumbent_kept_when_tied(self):
        troops = [troop(1, owner="1"), troop(2, owner="0")]
        plan = dispatch(self.workers, posts_for(city(), self.workers, troops, []))
        self.assertEqual((plan["0"].address, plan["1"].address), (2, 1))

    def test_construction(self):
        def pick(c, sector=self.d):
            return construction(c, self.troops, [sector], self.rows, 1)
        self.assertEqual(pick(city()).key, "JZ40004")
        self.assertTrue(pick(city(funds=289)).delay)
        self.assertIsNone(pick(city(), replace(self.d, projects=(("JZ40004", 22),))))
        self.assertIsNone(pick(city(), replace(self.d, sites=((111, 1, False),))))
        self.assertEqual(pick(city(), replace(self.d, buildings=("JZ40004",))).key, "JZ20001")
        self.assertEqual(pick(city(910, grain=1000)).key, "JZ20001")


class HousingPlan(unittest.TestCase):
    def test_spouse_priority_capacity_and_city(self):
        high = House(1, "平原", 1, 2, 900, 500, (), 1)
        low = House(2, "平原", 2, 1, 600, 900, (), 0)
        other = House(3, "南皮", 1, 2, 1000, 1000, (), 0)
        spouse = Resident("甲", "平原", True)
        retainer = Resident("乙", "平原", False)
        self.assertEqual(assignments([low, other, high], [retainer, spouse]),
                         [Placement(spouse, high), Placement(retainer, low)])

    def test_swap_keeps_both_housed_and_stabilizes(self):
        high = House(1, "平原", 1, 1, 900, 500, ("乙",), 0)
        low = House(2, "平原", 2, 1, 600, 900, ("甲",), 0)
        spouse = Resident("甲", "平原", True)
        retainer = Resident("乙", "平原", False)
        self.assertEqual(assignments([high, low], [retainer, spouse]),
                         [Placement(spouse, high, low, retainer)])
        self.assertEqual(assignments([replace(high, residents=("甲",)), replace(low, residents=("乙",))],
                                     [retainer, spouse]), [])
        self.assertEqual(assignments([high], [retainer, spouse]), [])

    def test_make_room_only_with_a_local_replacement(self):
        high = House(1, "平原", 1, 1, 900, 500, ("乙",), 0)
        low = House(2, "平原", 2, 1, 600, 900, (), 0)
        spouse = Resident("甲", "平原", True)
        retainer = Resident("乙", "平原", False)
        self.assertEqual(assignments([high, low], [spouse, retainer]),
                         [Placement(retainer, low, high), Placement(spouse, high)])
        self.assertEqual(assignments([high, low], [spouse, retainer], {"甲"}), [])
        old_home = replace(high, city="南皮")
        self.assertEqual(assignments([old_home, low], [retainer]), [Placement(retainer, low, old_home)])
        self.assertEqual(assignments([old_home, replace(low, hired=1)], [retainer]), [])

    def test_upgraded_houses_and_non_residential_buildings(self):
        catalog = {key: dict(type=kind, baseBuilding=base, npcCapacity=5)
                   for key, kind, base in (("宅", "2", ""), ("砖宅", "0", "宅"),
                                           ("豪宅", "0", "砖宅"), ("酒馆", "4", ""))}
        self.assertTrue(residential(catalog, "豪宅"))
        self.assertFalse(residential(catalog, "酒馆"))


class EvacuationPlan(unittest.TestCase):
    def test_empty_garrison_evacuation_requires_a_direct_safe_city(self):
        manager = Domestic.__new__(Domestic)
        source, nearby, remote = [SimpleNamespace(identifier=str(n), address=n, owner="主角",
                                                   values={"军粮": 30000}) for n in range(1, 4)]
        armies = {"1": [], "2": [troop(2)], "3": [troop(3, gap=0)]}
        manager.game = SimpleNamespace(city_troops=lambda c: armies[c.identifier], private_troops=lambda: [])
        manager._list = lambda addr: [nearby.address] if addr == source.address + 0x148 else []
        attack = CityAttack(("刘岱",), 20000, False)
        cities = [source, nearby, remote]
        self.assertEqual(manager.evacuation_orders(cities, {"1": attack}), {"1": nearby})
        self.assertEqual(manager.evacuation_orders(cities, {"1": attack, "2": attack}), {"1": None})
        self.assertEqual(manager.evacuation_orders(cities, {"1": replace(attack, fighting=True)}), {"1": None})
        armies["1"] = [troop(1)]
        self.assertEqual(manager.evacuation_orders(cities, {"1": attack}), {})


class ClosingOperations(unittest.TestCase):
    def test_close_does_not_free_pages_used_by_a_pending_callback(self):
        for result, released in ((258, 0), (0, 2)):
            with self.subTest(result=result):
                remote = RemoteRoutine(None)
                remote.pending = (11, 12, 13, 14)
                with (patch("remote.wait", return_value=result), patch("remote.release") as free,
                      patch("remote.close_handle") as handles):
                    remote.close()
                self.assertIsNone(remote.pending)
                self.assertEqual(free.call_count, released)
                self.assertEqual(handles.call_count, 2)


if __name__ == "__main__":
    unittest.main()
