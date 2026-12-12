"""Cross-city allocation using roads, local workloads and current relationships."""

from collections import defaultdict, deque
from dataclasses import dataclass
from time import monotonic

from domestic_plan import aptitude


@dataclass(frozen=True)
class Border:
    level: int
    reason: str

    @property
    def label(self):
        return ("前线", "二线", "大后方")[self.level]


def classify(roads, owners, names, lord):
    """Count friendly road hops to another faction. Empty neighbours need a watch."""
    own = {k for k in roads if owners[k] == lord}
    direct = {k: sorted(names[n] for n in roads[k] if owners[n] and n not in own) for k in own}
    dist = {k: 0 for k in own if direct[k]}
    todo = deque(dist)
    while todo:
        here = todo.popleft()
        for n in roads[here] & own:
            if n not in dist:
                dist[n] = dist[here]+1
                todo.append(n)
    result = {}
    for k in own:
        vacant = sorted(names[n] for n in roads[k] if not owners[n])
        if direct[k]:
            result[k] = Border(0, "接壤其他势力的" + "、".join(direct[k]))
        elif dist.get(k) == 1:
            result[k] = Border(1, "距前线一段己方道路，保留支援人手")
        elif vacant:
            result[k] = Border(1, "邻近空城" + "、".join(vacant) + "，保留警戒人手")
        else:
            why = f"距前线 {dist[k]} 段己方道路" if k in dist else "周边均为己方城池"
            result[k] = Border(2, why + "，优先向前线提供人手")
    return result


def link(bonds, a, b, weight, label):
    if a and b and a != b:
        for x, y in ((a, b), (b, a)):
            if weight > bonds[x].get(y, (0, ""))[0]:
                bonds[x][y] = weight, label


def family_links(records):
    """Build symmetric links. The 'other' values are signed relationship tiers."""
    bonds = defaultdict(dict)
    siblings = defaultdict(list)
    for key, (parents, children, kin, oath, couples, spouses, other) in records.items():
        for p in parents:
            if p:
                siblings[p].append(key)
                link(bonds, key, p, 38, "亲子")
        for child in children:
            link(bonds, key, child, 38, "亲子")
        for relative in kin:
            link(bonds, key, relative, 32, "亲属")
        for k, value in oath.items():
            if value > 0:
                link(bonds, key, k, 44, "结义")
        for k, value in couples.items():
            if value > 0:
                link(bonds, key, k, 36, "情缘")
        for k in spouses:
            link(bonds, key, k, 52, "夫妻")
        for k, value in other.items():
            if value >= 2:
                link(bonds, key, k, min(24, value*5), "好友")
    for group in siblings.values():
        for i, a in enumerate(group):
            for b in group[:i]:
                link(bonds, a, b, 35, "手足")
    return bonds


@dataclass(frozen=True)
class Move:
    worker: object
    source: str
    dest: str
    reason: str


@dataclass
class Allocation:
    borders: dict
    counts: dict
    goals: dict
    moves: list
    contacts: dict
    floors: dict


def quota(reviews, borders, counts):
    """Cover essentials first, then apportion surplus with decreasing marginal priority."""
    floors, demand = {}, {}
    for k, r in reviews.items():
        level = borders[k].level
        needed = sum(p.job == 2 for p in r.posts)
        order = int(r.city.values["治安"] < 850)
        economy = len({p.skill for p in r.posts if p.job == 1 and p.urgency >= 80})
        floors[k] = max((4, 3, 2)[level], needed + order + economy)
        demand[k] = floors[k] + (8, 4, 1)[level] + min(2, len(r.districts)//3)
    goals = dict.fromkeys(reviews, 0)
    for _ in range(sum(counts.values())):
        def priority(k):
            n = goals[k]
            # Retain existing staff on ties. No city gets a second officer before
            # each has one, then clear essential gaps before adding reserve staff.
            return (n == 0, n < floors[k], demand[k]/(n+1), counts[k] > n, k)
        goals[max(reviews, key=priority)] += 1
    return goals, floors


def allocate(reviews, borders, bonds, protected, cooldown, now=None):
    now = monotonic() if now is None else now
    where, names, counts = {}, {}, {}
    for k, r in reviews.items():
        counts[k] = sum(not w.blocked or w.blocked == "调动途中" for w in r.workers)
        for w in r.workers:
            if w.key in where:
                raise ValueError("武将同时出现在两座城市，本轮暂缓调任。")
            where[w.key], names[w.key] = k, w.name
    goals, floors = quota(reviews, borders, counts)
    seats = counts.copy()
    moves = []
    available = {}
    for k, r in reviews.items():
        # Always keep an incumbent for each urgent post. Idle officers and
        # auxiliary posts can be moved without disrupting troops or projects.
        reserved = {key for key, p in r.plan.items() if p.job in (2, 3) or p.urgency >= 80}
        reserved.update(t.officer_id for t in r.troops if t.needs_training)
        reserved.update(d.manager for d in r.districts if d.projects)
        available[k] = [w for w in r.workers if not w.blocked and w.key not in protected
                        and w.key not in reserved and w.job != 3
                        and cooldown.get(w.key, 0) <= now]
    contacts = {}
    for key, home in where.items():
        close = [(weight, label, names[other], where[other]) for other, (weight, label)
                 in bonds.get(key, {}).items() if other in where]
        if close:
            contacts[key] = "、".join(f"{name}（{label}，{reviews[town].city.name}）"
                                      for _, label, name, town in sorted(close, reverse=True)[:3])

    def ties(key, town):
        return sorted(((weight, label, names[friend]) for friend, (weight, label)
                       in bonds.get(key, {}).items() if where.get(friend) == town), reverse=True)[:2]

    def best_move(src, dest, w, skill):
        join, leave = ties(w.key, dest), ties(w.key, src)
        bonus = sum(a for a, _, _ in join) - sum(a for a, _, _ in leave)
        fit = aptitude(w, skill)[0]
        importance = reviews[src].plan.get(w.key)
        loss = 0 if not importance else importance.urgency//2
        return fit + bonus - loss - (8 if w.job else 0), join, fit

    # One small batch per minute. Reconsider changed borders and arrivals next time.
    while len(moves) < 6:
        sources = [k for k in reviews if seats[k] > max(floors[k], goals[k]) and available[k]]
        dests = [k for k in reviews if seats[k] < goals[k]]
        if not sources or not dests:
            break
        dest = max(dests, key=lambda k: (seats[k] == 0, seats[k] < floors[k],
                                         (goals[k]-seats[k])/goals[k], -borders[k].level))
        r = reviews[dest]
        gaps = [p for p in r.posts if p not in r.plan.values()]
        number = seats[dest]-counts[dest]
        skill = gaps[number].skill if number < len(gaps) else (
            ("征兵", "训练", "城防")[number % 3] if borders[dest].level == 0 else "农业")
        options = [(best_move(k, dest, w, skill), k, w) for k in sources for w in available[k]]
        (_, join, fit), src, worker = max(options, key=lambda opt: (opt[0][0], opt[2].key))
        why = (f"{borders[src].label}可调出，{borders[dest].label}需补人，"
               f"{skill}适性 {fit}，调出后留 {seats[src]-1} 人")
        if join:
            why += "，可与" + "、".join(f"{name}（{label}）" for _, label, name in join) + "同城"
        moves.append(Move(worker, src, dest, why))
        seats[src] -= 1
        seats[dest] += 1
        where[worker.key] = dest
        available[src].remove(worker)
    # With balanced numbers, allow one exchange of genuinely spare officers.
    # Require a strict net gain for the pair, excluding their mutual link as
    # they will still be in different towns after the swap.
    if not moves and seats == goals:
        idle = {w.key: w for k in reviews if seats[k] > floors[k]
                for w in available[k] if not w.job and w.key not in reviews[k].plan}
        best = 0
        for a, first in idle.items():
            src = where[a]
            for friend, (_, relation) in bonds.get(a, {}).items():
                dest = where.get(friend)
                if not dest or dest == src:
                    continue
                for second in available[dest]:
                    b = second.key
                    if b == friend or b not in idle:
                        continue
                    gain = sum(strength * ((where.get(k) == end) - (where.get(k) == start))
                               for key, start, end in ((a, src, dest), (b, dest, src))
                               for k, (strength, _) in bonds.get(key, {}).items() if k not in (a, b))
                    if gain > best:
                        best = gain
                        reason = f"两地均有富余，{first.name}与{names[friend]}（{relation}）可同城，互调待命人员"
                        moves = [Move(first, src, dest, reason), Move(second, dest, src, reason)]
    return Allocation(borders, counts, goals, moves, contacts, floors)
