"""County administration and guarded decisions for a single month's budget."""

from dataclasses import dataclass
from domestic_plan import needs

FOCUS = ("商业", "农业", "防御")


@dataclass(frozen=True)
class County:
    address: int
    name: str
    chief: str
    population: int
    size: int
    defence: float
    fort: int
    money: int
    focus: int
    expanding: int
    upgrading: int
    threshold: int

    @property
    def active(self):
        return self.expanding > 0 or self.upgrading > 0

    @property
    def status(self):
        if self.expanding:
            return f"扩建中 · 剩 {self.expanding} 天"
        if self.upgrading:
            return f"防御升级中 · 剩 {self.upgrading} 天"
        return f"{('小','中','大')[self.size]}县 · {('阵','砦','城塞')[self.fort]}"


@dataclass(frozen=True)
class CountyPlan:
    county: County
    officer: object
    focus: int
    monthly: int
    project: str
    cost: int
    reason: str


def counties_for(r, counties, border, protected):
    """Avoid assigning the same worker twice and reserve three months of expenses."""
    reserve, grain, _ = needs(r.city, r.troops)
    funds = r.city.values["资金"] - reserve
    if r.build and not r.build.delay:
        funds -= r.build.price
    busy = {t.officer_id for t in r.troops} | {d.manager for d in r.districts}
    choices = [w for w in r.workers if not w.blocked and w.job in (0, 4, 5) and w.key not in busy
               and w.key not in protected and (w.key not in r.plan or r.plan[w.key].urgency < 60)]
    slots = min(len(choices), max(0, sum(not w.blocked for w in r.workers) -
                                   max(2, sum(p.urgency >= 60 for p in r.posts))))
    choices.sort(key=lambda w: (not w.job, w.attrs[3], w.attrs[2], w.key), reverse=True)
    result = []
    monthly = min(500, max(0, funds//(3*max(1, len(counties))))//50*50)
    funds -= monthly*len(counties)*3
    for county in sorted(counties, key=lambda x: (-x.population, x.name)):
        officer = None
        why = []
        if not county.chief and slots:
            officer = choices.pop(0)
            slots -= 1
            why.append(f"拟任{officer.name}，政略 {officer.attrs[3]} 影响工期")
        elif not county.chief:
            why.append("暂无富余人选，保留城内关键岗位")
        else:
            why.append("保留现任县令")
        limit = (300, 600, 0)[county.fort]
        weak = county.fort < 2 and county.defence <= limit
        if border.level == 0 and weak:
            focus = 2
            why.append(f"前线防御 {county.defence:.1f}，超过 {limit} 可升级")
        elif r.city.values["军粮"] < grain:
            focus = 1
            why.append("军粮不足，重点发展农业")
        else:
            focus = 0
            why.append("发展商业补充军费")
        project, cost = "", 0
        if not county.active:
            can_expand = county.size < 2 and county.population > county.threshold
            can_upgrade = county.fort < 2 and not weak
            if can_upgrade and (border.level == 0 or not can_expand):
                project, cost = "防御升级", (3000 if not county.size else 6000)
            elif can_expand:
                project, cost = "规模扩建", (5000 if not county.size else 7500)
            if not can_expand and county.size < 2:
                why.append(f"人口需超过 {county.threshold} 才可扩建，还差 {county.threshold + 1 - county.population} 人")
            if project:
                if funds < cost or not (county.chief or officer):
                    why.append(f"{project}需 {cost} 金，等待县令或预算")
                    project, cost = "", 0
                else:
                    funds -= cost
                    why.append(f"{project}需 {cost} 金，已预留军费和三个月投资")
        if monthly < 500:
            why.append("按剩余预算限制每月投资")
        result.append(CountyPlan(county, officer, focus, monthly, project, cost, "。".join(why)))
    return result
