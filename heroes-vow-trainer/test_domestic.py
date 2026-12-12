"""Offline regression tests, no live process needed."""
import itertools
import unittest
from dataclasses import replace
from types import SimpleNamespace

from domestic_plan import District, Worker, construction, dispatch, matching, posts_for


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
        self.assertEqual([p.skill for p in posts[:3]], ["治安", "征兵", "农业"])

    def test_training_and_protected_command(self):
        troops = [troop(1, 0), troop(2, 0, trained=True), troop(3, owner="主角")]
        posts = posts_for(city(1000), self.workers, troops, [])
        self.assertEqual([(p.address, p.skill) for p in posts if p.job == 2], [(1, "训练")])

    def test_incumbent_kept_when_tied(self):
        troops = [troop(1, owner="1"), troop(2, owner="0")]
        plan = dispatch(self.workers, posts_for(city(), self.workers, troops, []))
        self.assertEqual((plan["0"].address, plan["1"].address), (2, 1))

    def test_construction(self):
        def pick(c, sector=self.d, visible=False):
            return construction(c, self.troops, [sector], self.rows, 1, visible)
        self.assertEqual(pick(city()).key, "JZ40004")
        self.assertTrue(pick(city(funds=289)).delay)
        self.assertTrue(pick(city(), visible=True).delay)
        self.assertIsNone(pick(city(), replace(self.d, projects=(("JZ40004", 22),))))
        self.assertIsNone(pick(city(), replace(self.d, sites=((111, 1, False),))))
        self.assertEqual(pick(city(), replace(self.d, buildings=("JZ40004",))).key, "JZ20001")
        self.assertEqual(pick(city(910, grain=1000)).key, "JZ20001")


if __name__ == "__main__":
    unittest.main()
