import unittest
from dataclasses import replace
from types import SimpleNamespace as NS
from unittest.mock import Mock

from county import County, counties_for
from domestic_plan import Post, Worker
from domestic_panel import DomesticPanel, apply_transfers
from domestic_strategy import Border, Move, allocate, classify, family_links, grouped_officers
from domestic import Domestic, APPOINT_CHIEF, EXPAND_COUNTY, FORTIFY_COUNTY


def team(name, size, funds=10000):
    people = [Worker(name+str(i), name+str(i), i+1, 0, (80, 80, 80, 90-i, 80, 80), (2,)*24)
              for i in range(size)]
    return NS(workers=people, troops=[], posts=[], districts=[], plan={}, build=None,
              awaiting_transfer=set(),
              city=NS(identifier=name, name=name, owner="lord", address=1,
                      values={"治安": 800, "资金": funds, "军粮": 20000}))


class Redistribution(unittest.TestCase):
    def test_manage_now_cancels_scheduled_round_without_starting_twice(self):
        panel = DomesticPanel.__new__(DomesticPanel)
        panel.manager, panel.frame, panel.tick, panel.stop = Mock(), Mock(), Mock(), Mock()
        panel.timer, panel.thread = "scheduled", None
        panel.manage_now()
        panel.frame.after_cancel.assert_called_once_with("scheduled")
        panel.stop.clear.assert_called_once()
        panel.tick.assert_called_once_with(once=True)
        self.assertIsNone(panel.timer)
        panel.thread = Mock()
        panel.manage_now()
        panel.tick.assert_called_once_with(once=True)

    def test_failed_group_precheck_keeps_other_transfers_and_city_work_running(self):
        cities = {k: team(k, 1).city for k in "AB"}
        workers = team("B", 5).workers
        moves = [Move(w, "B", "A", "", "同组归队" if i < 4 else "待命")
                 for i, w in enumerate(workers)]
        manager = NS(fixed_groups=[("B0", "B1"), ("B2", "B3")], remote=NS(pending=None))
        applied = []

        def transfer(move, cities, floor, enabled, *, residence):
            if move.worker.key == "B1":
                raise ValueError("组员任务已变化")
            if enabled():
                applied.append(move.worker.key)

        manager.transfer = transfer
        notes, errors = {"A": [], "B": []}, []
        strategy = NS(moves=moves, floors={"B": 0}, lord_city="A")
        self.assertTrue(apply_transfers(manager, strategy, cities, notes, errors, lambda: True))
        self.assertEqual(applied, ["B2", "B3", "B4"])
        self.assertEqual(errors, ["组员任务已变化"])

    def test_sworn_group_reunites_with_ruler_and_cannot_be_split(self):
        reviews = {k: team(k, 3) for k in "AB"}
        borders = {k: Border(0, "") for k in reviews}
        reviews["A"].workers[0] = replace(reviews["A"].workers[0], key="lord", blocked="主角自行行动")
        group = [("lord", "B0", "B1")]
        for i in (1, 2):
            reviews["A"].workers[i] = replace(reviews["A"].workers[i], blocked="家族研发")
        result = allocate(reviews, borders, {}, set(), {}, lord_city="A", fixed_groups=group)
        self.assertEqual([(m.worker.key, m.dest, m.purpose) for m in result.moves][:2],
                         [("B0", "A", "同组归队"), ("B1", "A", "同组归队")])
        reviews["B"].workers[1] = replace(reviews["B"].workers[1], blocked="家族研发")
        result = allocate(reviews, borders, {}, set(), {}, lord_city="A", fixed_groups=group)
        self.assertEqual([m.worker.key for m in result.moves], ["B2"])
        self.assertIn("暂缓团聚", result.transfer_notes["B0"])

    def test_friends_can_exchange_within_same_faction(self):
        reviews = {k: team(k, 2) for k in "AB"}
        borders = {k: Border(0, "") for k in reviews}
        p = Post(4, 0, "巡访", "巡访", 40, "")
        for k, r in reviews.items():
            r.posts, r.plan = [p], {k+"0": p}
            r.workers[1] = replace(r.workers[1], blocked="家族研发")
        affiliations = {w.key: "same" for r in reviews.values() for w in r.workers}
        result = allocate(reviews, borders, {}, set(), {}, lord_city="A", affiliations=affiliations,
                          faction_names={"same": "同阵营"}, friendships={"A0": {"B1": 5}, "B1": {"A0": 5}})
        self.assertEqual([m.worker.key for m in result.moves], ["A0", "B0"])
        self.assertIn("好友 +5", result.moves[0].reason)

    def test_overlapping_ties_and_large_group_move_together(self):
        reviews = {"A": team("A", 1), "B": team("B", 8)}
        borders = {k: Border(0, "") for k in reviews}
        data = {"sworn_groups": [{"members": ["A0", "B0"]}],
                "friendship_level_8": [[f"B{i}", f"B{i+1}", 8] for i in range(7)]}
        groups = grouped_officers(data)
        self.assertEqual(len(groups), 1)
        result = allocate(reviews, borders, {}, {"A0"}, {}, lord_city="A", fixed_groups=groups)
        self.assertEqual(len(result.moves), 8)
        self.assertTrue(all(m.dest == "A" and m.purpose == "同组归队" for m in result.moves))

    def test_weighted_fill_preserves_core_aptitude(self):
        reviews = {"A": team("A", 14), "B": team("B", 2)}
        borders = {k: Border(0, "") for k in reviews}
        reviews["B"].workers[0] = replace(reviews["B"].workers[0], blocked="家族研发")
        reviews["B"].workers[1] = replace(reviews["B"].workers[1], blocked="家族研发")
        reviews["B"].posts = [Post(3, 0, "治安", "治安", 120, "")]
        reviews["A"].workers[0] = replace(reviews["A"].workers[0], attrs=(90,)*6)
        reviews["A"].workers[1] = replace(reviews["A"].workers[1], attrs=(87,)*6)
        reviews["A"].workers[2] = replace(reviews["A"].workers[2], attrs=(83,)*6)
        affiliations = dict(A1="red", A2="red", B0="red", B1="red")
        result = allocate(reviews, borders, {}, set(), {}, lord_city="A", affiliations=affiliations,
                          faction_names={"red": "红方"}, friendships={"A1": {"B0": 5}, "A2": {"B0": 6, "B1": 6}})
        self.assertEqual(result.moves[0].worker.key, "A1")
        self.assertIn("好友 +5", result.moves[0].reason)
        self.assertIn("阵营 +2", result.moves[0].reason)

    def test_faction_exchange_preserves_each_city(self):
        reviews = {k: team(k, 3) for k in "AB"}
        borders = {k: Border(0, "") for k in reviews}
        p = Post(1, 11, "商业区", "商业", 55, "")
        for k, r in reviews.items():
            r.posts = [p]
            r.plan = {k+"0": p}
            r.workers[0] = replace(r.workers[0], job=1)
            for i in (1, 2):
                r.workers[i] = replace(r.workers[i], blocked="家族研发")
        affiliations = dict(A0="red", A1="blue", A2="blue", B0="blue", B1="red", B2="red")
        labels = {"red": "红方", "blue": "蓝方"}

        def plan(cooldown=None):
            return allocate(reviews, borders, {}, set(), cooldown or {}, now=0, lord_city="A",
                            affiliations=affiliations, faction_names=labels)

        self.assertEqual([(m.worker.key, m.dest, m.purpose) for m in plan().moves],
                         [("A0", "B", "加权互调"), ("B0", "A", "加权互调")])
        self.assertFalse(plan({"B0": 60}).moves)
        reviews["B"].workers[0] = replace(reviews["B"].workers[0], attrs=(30,)*6)
        self.assertFalse(plan().moves)

    def test_residence_collects_idle_and_spouses_before_quotas(self):
        reviews = {"A": team("A", 10), "B": team("B", 3), "C": team("C", 1)}
        borders = {k: Border(0, "") for k in reviews}
        spouses = {"A0", "C0"}
        result = allocate(reviews, borders, {}, set(), {"C0": 600, "B0": 600}, now=1,
                          spouses=spouses, lord_city="A")
        self.assertEqual([m.worker.key for m in result.moves], ["C0", "B0", "B1", "B2"])
        self.assertTrue(all(m.dest == "A" for m in result.moves))
        self.assertEqual(result.goals, {"A": 14, "B": 0, "C": 0})
        for m in result.moves:
            reviews[m.source].workers.remove(m.worker)
            reviews["A"].workers.append(m.worker)
        self.assertFalse(allocate(reviews, borders, {}, set(), {}, spouses=spouses, lord_city="A").moves)
        self.assertFalse(allocate(reviews, borders, {}, set(), {}, spouses=spouses, lord_city="").moves)

    def test_keep_workers_and_fill_only_real_vacancies(self):
        reviews = {"A": team("A", 20), "B": team("B", 4), "C": team("C", 0)}
        borders = {k: Border(0, "") for k in reviews}
        p = Post(3, 0, "治安", "治安", 120, "")
        reviews["B"].posts = [p]
        reviews["B"].plan = {"B0": p}
        reviews["B"].workers[1] = replace(reviews["B"].workers[1], blocked="家族研发")
        reviews["C"].posts = [p]
        result = allocate(reviews, borders, {}, {"B2", "B3"}, {}, spouses={"B1", "A9"}, lord_city="A")
        self.assertEqual(len(result.moves), 1)
        self.assertEqual(result.moves[0].dest, "C")
        self.assertNotEqual(result.moves[0].worker.key, "A9")
        self.assertIn("研发", result.transfer_notes["B1"])

    def test_idle_household_returns_without_the_normal_batch_limit(self):
        reviews = {"A": team("A", 1), "B": team("B", 10)}
        borders = {k: Border(0, "") for k in reviews}
        r = reviews["B"]
        for i in (0, 1):
            r.workers[i] = replace(r.workers[i], job=2, blocked="军政已暂停")
        r.troops = [NS(officer_id="B1", needs_training=False)]
        r.workers[2] = replace(r.workers[2], blocked="负责私军")
        result = allocate(reviews, borders, {}, set(), {}, spouses={"B0","B1","B2"}, lord_city="A")
        self.assertEqual([m.worker.key for m in result.moves], ["B0","B3","B4","B5","B6","B7","B8","B9"])
        self.assertIn("部队", result.transfer_notes["B1"])
        self.assertIn("私军", result.transfer_notes["B2"])

    def test_ruler_uses_owned_station_on_map_and_owned_city_when_present(self):
        d = Domestic.__new__(Domestic)
        d.game = Mock()
        d.game.locate.return_value = ("lord", 0x1000, 0x2000)
        d.game.read.return_value = b"\x00"
        d.game.pointer.side_effect = {0x1200: 0x3000, 0x40D8: 0x5000, 0x60D8: 0x7000}.get
        d.game._city_directory.return_value = {"A": (0, 0x4000), "B": (0, 0x6000)}
        fields = {0x2040: "A", 0x3018: "B", 0x5010: "lord", 0x7010: "lord"}
        d._str = fields.get
        d._list = Mock(return_value=())
        d.game.integer.return_value = 10
        self.assertEqual(d._household("lord"), (set(), "A"))
        d.game.integer.return_value = 1
        self.assertEqual(d._household("lord"), (set(), "B"))
        fields[0x7010] = "other"
        self.assertEqual(d._household("lord"), (set(), "A"))
        d.game.read.return_value = b"\x01"
        self.assertEqual(d._household("lord"), (set(), ""))

    def test_recheck_lord_and_marriage_before_transfer(self):
        d = Domestic.__new__(Domestic)
        d.game, d._owned, d._call = Mock(), Mock(), Mock()
        cities = {k: team(k, 1).city for k in "AB"}
        cities["B"].address = 2
        worker = team("B", 1).workers[0]
        for purpose, spouses, where in (("待命", set(), ""), ("夫人", set(), "A"),
                                        ("夫人", {"B0"}, "B"), ("调配", {"B0"}, "B")):
            d._household = Mock(return_value=(spouses, where))
            with self.assertRaisesRegex(ValueError, "君主位置"):
                d.transfer(Move(worker, "B", "A", "", purpose), cities, 0, lambda: True)
        d._call.assert_not_called()

    def test_subordinate_cities_buffer_and_city_capture_recalculates_frontier(self):
        roads = {"南皮": {"中山", "右北平", "平原"}, "中山": {"南皮", "蓟", "巨鹿"},
                 "右北平": {"南皮", "蓟"}, "平原": {"南皮", "巨鹿"},
                 "蓟": {"中山", "右北平"}, "巨鹿": {"中山", "平原"}}
        owners = {"南皮": "刘备", "平原": "刘备", "中山": "刘虞", "蓟": "刘虞",
                  "右北平": "公孙瓒", "巨鹿": "其他"}
        names = {key: key for key in roads}
        subjects = {"公孙瓒"}
        current = classify(roads, owners, names, "刘备", subjects=subjects)
        self.assertEqual(set(current), {"南皮", "平原"})
        self.assertEqual(current["南皮"].level, 0)
        self.assertEqual(current["南皮"].reason, "接壤非从属势力的中山。从属屏障：右北平")
        owners.update({"中山": "刘备", "蓟": "刘备"})
        after = classify(roads, owners, names, "刘备", subjects=subjects)
        self.assertEqual({k: b.level for k, b in after.items()}, {"南皮": 1, "平原": 0, "蓟": 1, "中山": 0})
        self.assertEqual(classify(roads, owners, names, "刘备", subjects=subjects,
                                  threatened={"南皮"})["南皮"].level, 0)
        self.assertEqual(classify(roads, owners, names, "刘备")["南皮"].level, 0)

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
