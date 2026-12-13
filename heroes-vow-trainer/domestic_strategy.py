"""Cross-city allocation using roads, local workloads and current relationships."""

from collections import Counter, defaultdict, deque
from dataclasses import dataclass
from itertools import combinations
from time import monotonic

from domestic_plan import aptitude, dispatch

MOVE_LIMIT = 6
FRIEND_WEIGHT = 0.75
FACTION_WEIGHT = 2


@dataclass(frozen=True)
class Border:
    level: int
    reason: str

    @property
    def label(self):
        return ("前线", "二线", "大后方")[self.level]


def classify(roads, owners, names, lord, *, subjects=(), threatened=()):
    """Measure distance to a frontier through owned and subordinate cities."""
    subjects = set(subjects) - {"", lord}
    own = {k for k in roads if owners[k] == lord}
    subject_cities = {k for k in roads if owners[k] in subjects}
    friendly = own | subject_cities
    direct = {k: sorted(names[n] for n in roads[k] if owners[n] and n not in friendly) for k in friendly}
    dist = {k: 0 for k in friendly if direct[k] or k in threatened}
    todo = deque(dist)
    while todo:
        here = todo.popleft()
        for n in roads[here] & friendly:
            if n not in dist:
                dist[n] = dist[here]+1
                todo.append(n)
    result = {}
    for k in own:
        vacant = sorted(names[n] for n in roads[k] if not owners[n])
        subjects_nearby = sorted(names[n] for n in roads[k] & subject_cities)
        buffer_note = "。从属屏障：" + "、".join(subjects_nearby) if subjects_nearby else ""
        if k in threatened:
            result[k] = Border(0, "本城有敌军来攻" + buffer_note)
        elif direct[k]:
            result[k] = Border(0, "接壤非从属势力的" + "、".join(direct[k]) + buffer_note)
        elif dist.get(k) == 1:
            result[k] = Border(1, "距前线一段友方道路，保留支援人手" + buffer_note)
        elif vacant:
            result[k] = Border(1, "邻近空城" + "、".join(vacant) + "，保留警戒人手" + buffer_note)
        else:
            why = f"距前线 {dist[k]} 段友方道路" if k in dist else "周边均由直属或从属势力控制"
            result[k] = Border(2, why + "，优先向前线提供人手" + buffer_note)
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


def grouped_officers(relations):
    """Merge overlapping fixed ties, so no pair can be split by moving another."""
    linked = defaultdict(set)
    edges = [(a, b) for a, b, _ in relations["friendship_level_8"]]
    for entry in relations["sworn_groups"]:
        first, *others = entry["members"]
        edges.extend((first, other) for other in others)
    for a, b in edges:
        linked[a].add(b)
        linked[b].add(a)
    groups, seen = [], set()
    for a in sorted(linked):
        if a in seen:
            continue
        group, waiting = set(), [a]
        while waiting:
            key = waiting.pop()
            if key not in group:
                group.add(key)
                waiting.extend(linked[key] - group)
        groups.append(tuple(sorted(group)))
        seen.update(group)
    return groups


def friendship_links(records):
    """Use each current game's tier once per pair. Average two recorded directions."""
    friendships = defaultdict(dict)
    for a, (_, _, _, _, _, _, other) in records.items():
        for b, tier in other.items():
            if a == b or b not in records or b in friendships[a]:
                continue
            reverse = records[b][-1].get(a, tier)
            weight = FRIEND_WEIGHT * (max(-8, min(8, tier)) + max(-8, min(8, reverse))) / 2
            friendships[a][b] = friendships[b][a] = weight
    return friendships


@dataclass(frozen=True)
class Move:
    worker: object
    source: str
    dest: str
    reason: str
    purpose: str = "调配"


@dataclass
class Allocation:
    borders: dict
    counts: dict
    goals: dict
    moves: list
    contacts: dict
    floors: dict
    transfer_notes: dict
    lord_city: str
    divided_groups: set


def follow_delay(r, w):
    """Keep real assignments intact. A paused military slot can be empty."""
    if w.blocked == "军政已暂停":
        if any(t.officer_id == w.key for t in r.troops):
            return "仍有部队挂名"
    elif w.blocked:
        return w.blocked
    if any(t.officer_id == w.key and t.needs_training for t in r.troops):
        return "正在征兵或训练"
    if any(d.manager == w.key and d.projects for d in r.districts):
        return "有在建工程"
    return ""


def unassigned(r, w):
    return (w.blocked in ("", "军政已暂停") and w.job in (0, 1, 2) and w.key not in r.plan
            and not any(t.officer_id == w.key for t in r.troops)
            and not any(d.manager == w.key for d in r.districts))


def divided_members(groups, locations, owner, lord_city):
    locations = dict(locations)
    if owner in locations and lord_city:
        locations[owner] = lord_city
    return {key for group in groups if len({locations[k] for k in group if k in locations}) > 1
            for key in group}


def group_reunions(reviews, workers, where, groups, protected, spouses, lord_city):
    """Plan whole groups, anchoring them to anyone who cannot leave."""
    locked = set()
    moves, notes = [], {}
    for keys in groups:
        present = [workers[key] for key in keys if key in workers]
        if len(present) < 2:
            continue
        locked.update(w.key for w in present)
        names = "、".join(w.name for w in present[:4])
        label = f"固定同城组 {names}" + (f"等 {len(present)} 人" if len(present) > 4 else "")
        main = reviews[where[present[0].key]].city.owner
        location = {w.key: lord_city if w.key == main and lord_city in reviews else where[w.key]
                    for w in present}
        cities = Counter(location.values())
        all_idle = all(unassigned(reviews[where[w.key]], w) for w in present)
        fixed = {location[w.key] for w in present
                 if w.key == main or w.key in protected or follow_delay(reviews[where[w.key]], w)}
        if lord_city in reviews and any(w.key in spouses for w in present):
            fixed.add(lord_city)
        if lord_city not in reviews and (main in location or any(w.key in spouses for w in present)):
            delay = "君主暂无可用的己方驻地"
            target = None
        elif len(fixed) > 1:
            delay = "组内成员分驻不同城市且当前无法离岗"
            target = None
        elif fixed:
            target = next(iter(fixed))
        elif lord_city in reviews and all_idle:
            target = lord_city
        else:
            def destination_priority(city):
                r = reviews[city]
                need = sum(p.urgency for p in r.posts if p.job in (1, 2, 3) and p not in r.plan.values())
                return cities[city], need, city == lord_city, city

            target = max(cities, key=destination_priority)
        moving = [w for w in present if target and location[w.key] != target]
        if not target:
            message = f"{label}，{delay}，暂缓团聚"
        elif moving and not (all_idle and target == lord_city) and len(moves) + len(moving) > max(MOVE_LIMIT, len(moving)):
            message = f"{label}，本轮名额不足，整组下轮复核"
        else:
            town = reviews[target].city.name
            message = f"{label}，共同驻守{town}"
            moves.extend(Move(w, where[w.key], target, message, "同组归队") for w in moving)
        notes.update((w.key, message) for w in present)
    return locked, moves, notes


def faction_score(counts, faction, src, dest):
    if not faction:
        return 0
    return FACTION_WEIGHT * (min(3, counts[dest][faction]) - min(3, counts[src][faction] - 1))


def weighted_exchange(reviews, available, affiliations, populations, friendships, lord_city):
    """Improve social scores while preserving both cities' productive capacity."""
    where = {w.key: key for key, r in reviews.items() for w in r.workers}
    options = []
    for left, right in combinations(reviews, 2):
        for first in available[left]:
            group = affiliations.get(first.key)
            for second in available[right]:
                other = affiliations.get(second.key)
                faction = (faction_score(populations, group, left, right)
                           + faction_score(populations, other, right, left)) if group != other else 0
                friends = sum(weight * (int(where.get(key) == dest) - int(where.get(key) == src))
                                   for worker, src, dest in ((first, left, right), (second, right, left))
                                   for key, weight in friendships.get(worker.key, {}).items()
                                   if key not in (first.key, second.key))
                if friends + faction > 0:
                    options.append((friends + faction, friends, faction, first, second, left, right))
    if not options:
        return []

    def capacity(plan, workers):
        # Preserve each covered post and the combined aptitude of core jobs
        # at each priority. Auxiliary posts only require continued coverage.
        coverage, scores = Counter(), Counter()
        for key, post in plan.items():
            coverage[post.title] += 1
            if post.job in (1, 2, 3):
                scores[post.urgency] += aptitude(workers[key], post.skill)[0]
        return coverage, scores

    rosters = {key: {w.key: w for w in r.workers if w.key not in r.awaiting_transfer}
               for key, r in reviews.items()}
    baseline = {key: capacity(r.plan, rosters[key]) for key, r in reviews.items()}

    def preserves(city, outgoing, incoming):
        roster = {k: w for k, w in rosters[city].items() if k != outgoing.key}
        roster[incoming.key] = incoming
        plan = dispatch(roster.values(), reviews[city].posts)
        if incoming.key not in plan and city != lord_city:
            return False
        coverage, scores = capacity(plan, roster)
        old_coverage, old_scores = baseline[city]
        return all(coverage[k] >= v for k, v in old_coverage.items()) and all(
            scores[k] >= v for k, v in old_scores.items())

    options.sort(key=lambda o: (-o[0], -o[1], o[3].key, o[4].key))
    for _, friends, faction, first, second, left, right in options:
        if not preserves(left, first, second) or not preserves(right, second, first):
            continue
        reason = f"对调{first.name}与{second.name}，两城岗位均可接手，好友 {friends:+g}，阵营 {faction:+g}"
        pair = [Move(first, left, right, reason, "加权互调"), Move(second, right, left, reason, "加权互调")]
        return sorted(pair, key=lambda move: bool(move.worker.job))
    return []


def quota(reviews, borders, counts, lord_city="", protected=()):
    """Cover essentials first, then apportion surplus with decreasing marginal priority."""
    floors, demand = {}, {}
    for k, r in reviews.items():
        level = borders[k].level
        needed = sum(p.job == 2 for p in r.posts)
        order = int(r.city.values["治安"] < 850)
        economy = len({p.skill for p in r.posts if p.job == 1 and p.urgency >= 80})
        floors[k] = max((4, 3, 2)[level], needed + order + economy)
        demand[k] = floors[k] + (8, 4, 1)[level] + min(2, len(r.districts)//3)
    # A non-residence needs officers for actual work only. County/private
    # appointments and retained auxiliary duties occupy separate seats.
    limits = {}
    if lord_city in reviews:
        for k, r in reviews.items():
            extra = sum(not w.blocked and w.key not in r.plan and (w.key in protected or w.job >= 3)
                        for w in r.workers)
            limits[k] = len(r.posts) + extra
    goals = dict.fromkeys(reviews, 0)
    total = sum(counts.values())
    for i in range(total):
        def priority(k):
            n = goals[k]
            # Retain existing staff on ties. No city gets a second officer before
            # each has one, then clear essential gaps before adding reserve staff.
            return (n == 0, n < floors[k], demand[k]/(n+1), counts[k] > n, k)
        candidates = [k for k in reviews if not limits or goals[k] < limits[k]]
        if not candidates:
            goals[lord_city] += total - i
            break
        goals[max(candidates, key=priority)] += 1
    return goals, floors


def allocate(reviews, borders, bonds, protected, cooldown, now=None, *, spouses=(), lord_city=None,
             affiliations=None, faction_names=None, fixed_groups=(), friendships=None, divided_groups=()):
    """None selects general balancing. Without an owned residence, fill vacancies
    and hold idle officers until the ruler has a rally point.
    """
    now = monotonic() if now is None else now
    affiliations = affiliations or {}
    faction_names = faction_names or {}
    friendships = friendships or {}
    where, workers, counts = {}, {}, {}
    for k, r in reviews.items():
        counts[k] = sum(not w.blocked or w.blocked == "调动途中" for w in r.workers)
        for w in r.workers:
            if w.key in where:
                raise ValueError("武将同时出现在两座城市，本轮暂缓调任。")
            where[w.key], workers[w.key] = k, w
    goals, floors = quota(reviews, borders, counts, lord_city, protected)
    seats = counts.copy()
    locked, moves, transfer_notes = group_reunions(reviews, workers, where, fixed_groups, protected, spouses, lord_city)
    for move in moves:
        where[move.worker.key] = move.dest
        if not move.worker.blocked:
            seats[move.source] -= 1
            seats[move.dest] += 1
    available = {}
    names = {key: w.name for key, w in workers.items()}
    for k, r in reviews.items():
        # Resolve the ruler's household before quotas, cooldowns and exchanges.
        for w in r.workers:
            if w.key not in spouses or w.key in locked:
                continue
            if lord_city not in reviews:
                transfer_notes[w.key] = "君主暂无可用的己方驻地，夫人暂留原城"
            elif k == lord_city:
                transfer_notes[w.key] = "夫人与君主同城，保留驻地"
            else:
                delay = follow_delay(r, w)
                if not delay and w.key in protected:
                    delay = "担任要职"
                if not delay and len(moves) >= MOVE_LIMIT and not unassigned(r, w):
                    delay = "本轮调任名额已满"
                dest_name = reviews[lord_city].city.name
                if delay:
                    transfer_notes[w.key] = f"夫人待调往{dest_name}，{delay}，下轮复核"
                    continue
                moves.append(Move(w, k, lord_city, f"夫人优先调往君主所在的{dest_name}", "夫人"))
                if not w.blocked:
                    seats[k] -= 1
                    seats[lord_city] += 1
                where[w.key] = lord_city
        # Always keep an incumbent for each urgent post. Idle officers and
        # auxiliary posts can be moved without disrupting troops or projects.
        reserved = {key for key, p in r.plan.items() if p.job in (2, 3) or p.urgency >= 80}
        reserved.update(t.officer_id for t in r.troops if t.needs_training)
        reserved.update(d.manager for d in r.districts if d.projects)
        available[k] = [w for w in r.workers if not w.blocked and w.key not in protected and w.key not in spouses
                        and w.key not in reserved and w.key not in locked and w.job != 3
                        and cooldown.get(w.key, 0) <= now and not follow_delay(r, w)]
    contacts = {}
    for key, home in where.items():
        close = [(weight, label, names[other], where[other]) for other, (weight, label)
                 in bonds.get(key, {}).items() if other in where]
        if close:
            contacts[key] = "、".join(f"{name}（{label}，{reviews[town].city.name}）"
                                      for _, label, name, town in sorted(close, reverse=True)[:3])
    populations = {k: Counter() for k in reviews}
    for key, city in where.items():
        if key in affiliations:
            populations[city][affiliations[key]] += 1

    def ties(key, town):
        return sorted(((weight, label, names[friend]) for friend, (weight, label)
                       in bonds.get(key, {}).items() if where.get(friend) == town), reverse=True)[:2]

    def best_move(src, dest, w, skill):
        join, leave = ties(w.key, dest), ties(w.key, src)
        bonus = sum(a for a, _, _ in join) - sum(a for a, _, _ in leave)
        fit = aptitude(w, skill)[0]
        importance = reviews[src].plan.get(w.key)
        loss = 0 if not importance else importance.urgency//2
        faction = affiliations.get(w.key)
        if affiliations or friendships:
            same = faction_score(populations, faction, src, dest)

            def local_friends(city):
                weights = (value for key, value in friendships.get(w.key, {}).items() if where.get(key) == city)
                return sum(sorted(weights, key=abs, reverse=True)[:2])

            friends = max(-12, min(12, local_friends(dest) - local_friends(src)))
            return (fit + friends + same, fit, bonus - loss), join, fit, friends, same
        score = fit + bonus - loss - (8 if w.job else 0)
        return (score, fit, bonus), join, fit, 0, 0

    # One small batch per minute. Reconsider changed borders and arrivals next time.
    projected = defaultdict(list)
    for key, city in where.items():
        w = workers[key]
        if key not in reviews[city].awaiting_transfer:
            projected[city].append(w)
    changed = {city for m in moves for city in (m.source, m.dest)}
    gaps = {}
    for k, r in reviews.items():
        plan = dispatch(projected[k], r.posts) if k in changed else r.plan
        gaps[k] = [p for p in r.posts if p not in plan.values()]
    while len(moves) < MOVE_LIMIT:
        sources = [k for k in reviews if seats[k] > max(floors[k], goals[k]) and available[k]]
        dests = [k for k in reviews if seats[k] < goals[k] and (lord_city is None or gaps[k])]
        if not sources or not dests:
            break
        dest = max(dests, key=lambda k: (gaps[k][0].urgency if gaps[k] else 0,
                                         seats[k] == 0, seats[k] < floors[k],
                                         (goals[k]-seats[k])/goals[k], -borders[k].level))
        number = max(0, seats[dest]-counts[dest])
        post = gaps[dest].pop(0) if gaps[dest] else None
        skill = post.skill if post else (
            ("征兵", "训练", "城防")[number % 3] if borders[dest].level == 0 else "农业")
        options = [(best_move(k, dest, w, skill), k, w) for k in sources for w in available[k]]
        if post and post.job in (1, 2, 3):
            top_fit = max(r[2] for r, _, _ in options)
            options = [entry for entry in options if entry[0][2] >= top_fit - 6]
        (_, join, fit, friends, same), src, worker = max(options, key=lambda opt: (opt[0][0], opt[2].key))
        why = (f"{borders[src].label}可调出，{borders[dest].label}需补人，"
               f"{skill}适性 {fit}，调出后留 {seats[src]-1} 人")
        faction = affiliations.get(worker.key)
        if faction:
            if populations[dest][faction]:
                why += f"，接收城已有 {populations[dest][faction]} 名{faction_names[faction]}同阵营武将"
            populations[src][faction] -= 1
            populations[dest][faction] += 1
        if join:
            why += "，可与" + "、".join(f"{name}（{label}）" for _, label, name in join) + "同城"
        if affiliations or friendships:
            why += f"，加权 {fit + friends + same:g}（好友 {friends:+g}，阵营 {same:+g}）"
        moves.append(Move(worker, src, dest, why))
        seats[src] -= 1
        seats[dest] += 1
        where[worker.key] = dest
        available[src].remove(worker)
    if lord_city in reviews:
        home_name = reviews[lord_city].city.name
        for k, r in reviews.items():
            if k == lord_city:
                continue
            for w in r.workers:
                if (where[w.key] != k or w.key in spouses or w.key in locked or w.key in protected
                        or not unassigned(r, w)):
                    continue
                moves.append(Move(w, k, lord_city, f"本城无待办岗位，调往君主所在的{home_name}待命", "待命"))
    if (affiliations or friendships) and lord_city in reviews and not moves:
        moves = weighted_exchange(reviews, available, affiliations, populations, friendships, lord_city)
    # With balanced numbers, allow one exchange of genuinely spare officers.
    # Require a strict net gain for the pair, excluding their mutual link as
    # they will still be in different towns after the swap.
    if not affiliations and not friendships and lord_city is None and not moves and seats == goals:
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
    return Allocation(borders, counts, goals, moves, contacts, floors, transfer_notes, lord_city or "",
                      set(divided_groups))
