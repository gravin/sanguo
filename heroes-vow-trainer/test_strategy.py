import unittest
from dataclasses import replace
from types import SimpleNamespace as NS
from unittest.mock import Mock

from county import County, counties_for
from domestic_plan import Worker
from domestic_strategy import Border, allocate, classify, family_links
from domestic import Domestic, APPOINT_CHIEF, EXPAND_COUNTY, FORTIFY_COUNTY


def team(name, size, funds=10000):
    people = [Worker(name+str(i), name+str(i), i+1, 0, (80, 80, 80, 90-i, 80, 80), (2,)*24)
              for i in range(size)]
    return NS(workers=people, troops=[], posts=[], districts=[], plan={}, build=None,
              city=NS(identifier=name, name=name, owner="lord", address=1,
                      values={"治安": 800, "资金": funds, "军粮": 20000}))


class Redistribution(unittest.TestCase):
    def test_real_roads(self):
        roads = {"A": {"B", "X"}, "B": {"A", "C"}, "C": {"B"}, "X": {"A"}}
        owners = dict(A="lord", B="lord", C="lord", X="other")
        borders = classify(roads, owners, {k:k for k in roads}, "lord")
        self.assertEqual([borders[k].level for k in 'ABC'], [0,1,2])
        reviews = {k:team(k, 20 if k=="C" else 1) for k in "ABC"}
        plan = allocate(reviews, borders, {}, {"C0"}, {"C1": 100}, now=0)
        self.assertGreater(plan.goals["A"], plan.goals["B"])
        self.assertGreater(plan.goals["B"], plan.goals["C"])
        self.assertEqual(len(plan.moves), 6)
        self.assertTrue(all(m.source == "C" and m.dest in "AB" for m in plan.moves))
        self.assertFalse({"C0", "C1"} & {m.worker.key for m in plan.moves})
        owners["X"] = ""
        self.assertEqual(classify(roads, owners, owners, "lord")["A"].level, 1)

    def test_bond_and_busy_protection(self):
        borders = {"A": Border(0,""), "B": Border(2,"")}
        reviews = {"A":team("A", 1), "B":team("B", 12)}
        r = reviews["B"]
        r.workers[0] = replace(r.workers[0], blocked="家族研发")
        r.workers[1] = replace(r.workers[1], job=3)
        r.troops = [NS(officer_id="B2", needs_training=True)]
        bonds = family_links({"A0": ((), (), (), {}, {}, ["B9"], {})})
        result = allocate(reviews, borders, bonds, {"B3"}, {}, now=1)
        self.assertEqual(result.moves[0].worker.key, "B9")
        self.assertIn("夫妻", result.moves[0].reason)
        self.assertFalse({m.worker.key for m in result.moves} & {"B0", "B1", "B2", "B3"})
        self.assertGreaterEqual(12-1-len(result.moves), result.floors["B"])

    def test_exchange_and_cooldown(self):
        reviews = {k:team(k,6) for k in "AB"}
        borders = {k:Border(1, "") for k in reviews}
        bonds = family_links({"A1": (("parent",), (), (), {"B1": 100}, {}, [], {"A5":-4}),
                              "B3": (("parent",), (), (), {}, {}, [], {"A4":4})})
        self.assertEqual(bonds["B3"]["A1"][1], "手足")
        self.assertEqual(bonds["A4"]["B3"][1], "好友")
        self.assertNotIn("A5", bonds["A1"])
        result = allocate(reviews, borders, bonds, set(), {}, now=1)
        self.assertEqual(len(result.moves), 2)
        self.assertEqual(result.moves[0].source, result.moves[1].dest)
        cooldown = {w.key:600 for r in reviews.values() for w in r.workers}
        self.assertFalse(allocate(reviews, borders, bonds, set(), cooldown, now=2).moves)


class Counties(unittest.TestCase):
    def setUp(self):
        self.r = team("A", 7, 40000)
        self.v = County(64,"清河","",7969,0,217,0,0,0,0,0,8000)
        self.border = Border(0, "")

    def decide(self, **changes):
        return counties_for(self.r, [replace(self.v, **changes)], self.border, set())[0]

    def test_distinct_officers_and_budget(self):
        other = replace(self.v, name="华", address=128)
        plans = counties_for(self.r, [self.v, other], self.border, {"A0"})
        self.assertEqual([p.officer.key for p in plans], ["A1","A2"])
        self.assertEqual([p.focus for p in plans], [2,2])
        self.assertEqual([p.monthly for p in plans], [500,500])
        self.r.city.values["资金"]=1000
        low = self.decide(population=9000)
        self.assertEqual((low.monthly, low.cost), (0,0))

    def test_strict_limits_and_single_project(self):
        self.assertFalse(self.decide(population=8000, defence=300).project)
        self.assertEqual(self.decide(population=8001).cost,5000)
        self.assertEqual(self.decide(population=8001, defence=301).cost,3000)
        self.assertEqual(self.decide(size=1, threshold=20000, population=20001).cost,7500)
        self.assertEqual(self.decide(size=1, fort=1, defence=601).cost,6000)
        self.assertFalse(self.decide(population=9000, upgrading=12).project)
        self.assertFalse(self.decide(population=9000, size=2, fort=2).project)
        self.assertIsNone(self.decide(chief="B").officer)

    def test_county_application_and_cancel(self):
        for values, action in [({"population":8001}, EXPAND_COUNTY), ({"defence":301}, FORTIFY_COUNTY)]:
            p = self.decide(**values)
            d = Domestic.__new__(Domestic)
            d.game = Mock(base=0)
            d.game.integer.return_value = 42
            d.game.city_troops.return_value = []
            d.game.owns_city.return_value = True
            d._owned = Mock()
            d._workers = Mock(return_value=self.r.workers)
            d._counties = Mock(return_value=({"A":[p.county]}, set()))
            d._county_args = Mock(return_value=b"")
            d._str = lambda field: (p.officer.key if d._call.called else "") if field == 64+0xa0 else (
                p.officer.key if field == p.officer.address + 0x30 else "lord")
            d._list = Mock(return_value=[1])
            d._call = Mock()
            d.govern_counties(self.r.city, [self.r.city], [p], lambda:False)
            self.assertFalse(d._call.called)
            d.govern_counties(self.r.city, [self.r.city], [p], lambda:True)
            self.assertEqual([c.args[1] for c in d._call.call_args_list], [APPOINT_CHIEF,action])
            self.assertTrue(d.game._commit_bytes.called)
