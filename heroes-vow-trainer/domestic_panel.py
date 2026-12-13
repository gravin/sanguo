"""Read-only city selector and the all-city domestic management loop."""

from collections import Counter
from threading import Event, Thread
from time import monotonic, strftime
import tkinter as tk
from tkinter import ttk

from domestic import AUTO_CONSTRUCTION, Domestic, MIN_FORMATION_PRICE
from county import FOCUS
from domestic_plan import JOBS, aptitude, formation_budget, needs, recruitment_shortages


INTERVAL = 60


def apply_transfers(manager, strategy, cities, notes, errors, enabled):
    """Precheck coordinated moves and keep unrelated assignments running."""
    groups = {key: i for i, group in enumerate(manager.fixed_groups) for key in group}

    def batch(move):
        if move.purpose == "同组归队":
            return move.purpose, groups.get(move.worker.key, move.worker.key)
        if move.purpose == "加权互调":
            return move.purpose, 0
        return None

    blocked = set()

    def record_error(move, error):
        key = batch(move)
        if key is not None:
            blocked.add(key)
        errors.append(str(error))
        notes[move.source].append(str(error))

    for move in strategy.moves:
        if not enabled():
            return False
        key = batch(move)
        if key is None or key in blocked:
            continue
        try:
            manager.transfer(move, cities, strategy.floors[move.source], lambda: False,
                             residence=strategy.lord_city)
        except (ValueError, OSError) as error:
            record_error(move, error)

    for move in strategy.moves:
        if not enabled() or manager.remote.pending:
            return False
        if batch(move) in blocked:
            continue
        try:
            manager.transfer(move, cities, strategy.floors[move.source], enabled,
                             residence=strategy.lord_city)
        except (ValueError, OSError) as error:
            record_error(move, error)
            continue
        route = f"{move.worker.name} {cities[move.source].name}→{cities[move.dest].name}"
        for k in (move.source, move.dest):
            notes[k].append(route + "（" + move.reason + "）")
    return not manager.remote.pending


class DomesticPanel:
    def __init__(self, frame, app):
        self.app = app
        self.frame = frame
        self.manager = None
        self.cities = {}
        self.reports = {}
        self.history = {}
        self.timer = self.thread = None
        self.stop = Event()
        self.enabled = tk.BooleanVar(value=False)
        self.progress = tk.StringVar(value="未开启 · 仅预览")
        self.summary = tk.StringVar()
        self.detail = tk.StringVar()
        self.last = tk.StringVar()
        bar = ttk.Frame(frame)
        bar.pack(fill="x")
        ttk.Label(bar, text="查看城市").pack(side="left")
        self.city = ttk.Combobox(bar, state="readonly", width=18)
        self.city.pack(side="left", padx=8)
        self.city.bind("<<ComboboxSelected>>", lambda _: app.run(self.refresh))
        ttk.Button(bar, text="刷新显示", command=lambda: app.run(self.refresh)).pack(side="left")
        self.check = ttk.Checkbutton(bar, text="自动内政管理", variable=self.enabled,
                                     command=self.toggle, state="disabled")
        self.check.pack(side="left", padx=(24, 8))
        self.now_button = ttk.Button(bar, text="立即管理", state="disabled",
                                     command=lambda: app.run(self.manage_now))
        self.now_button.pack(side="left", padx=(0, 8))
        ttk.Label(bar, text="每分钟管理 · 派工、治县、建造和分房").pack(side="left")
        ttk.Label(bar, textvariable=self.progress, foreground="#145980").pack(side="right")
        ttk.Label(frame, textvariable=self.summary).pack(anchor="w", pady=(8, 3))
        ttk.Label(frame, textvariable=self.last, wraplength=1010, foreground="#85500b").pack(anchor="w")
        split = ttk.Panedwindow(frame, orient="vertical")
        split.pack(fill="both", expand=True, pady=5)

        def table(title, columns, widths, height):
            box = ttk.LabelFrame(split, text=title, padding=3)
            split.add(box, weight=height)
            view = app.scrolling_table(box, columns)
            view.configure(height=height)
            for key, width in zip(columns, widths):
                view.heading(key, text=key)
                view.column(key, width=width, anchor="w", stretch=key == columns[-1])
            view.tag_configure("skip", foreground="#6a6a6a")
            view.tag_configure("wait", foreground="#975514")
            view.tag_configure("plan", foreground="#125887")
            view.tag_configure("shortage", foreground="#b42318")
            view.bind("<<TreeviewSelect>>", lambda _: self.describe(view))
            return view

        self.staff = table("驻军与武将  ·  当前分工来自游戏，建议按本轮数据计算",
                           ("部队 / 武将", "当前分工", "建议安排", "安排依据"), (145, 194, 190, 490), 9)
        self.sites = table("治县与公共设施  ·  投资、建造及升级会消耗城内资金",
                           ("县 / 街区", "当前负责人", "投资 / 工程 / 进度", "选择依据与现有设施"), (142, 112, 205, 560), 6)
        ttk.Label(frame, textvariable=self.detail, justify="left", wraplength=1020,
                  foreground="#254660").pack(anchor="w", fill="x")

    def connect(self, game):
        self.manager = Domestic(game)
        self.check.configure(state="normal")
        self.now_button.configure(state="normal")
        self.cities.clear()
        self.reports.clear()
        self.history.clear()
        self.city["values"] = ()
        self.city.set("")
        self.clear()

    def clear(self):
        for view in (self.staff, self.sites):
            view.delete(*view.get_children())
        self.summary.set("")
        self.last.set("")
        self.detail.set("点选一行看完整说明。治安低于 500 优先稳城，再保征兵。适性按基础属性和技能估算，同分优先留任。")

    def describe(self, view):
        if view.selection():
            self.detail.set("  ·  ".join(view.item(view.selection()[0], "values")))

    def refresh(self):
        self.app.connected()
        self.clear()
        self.cities = {f"{c.name} [{c.identifier}]": c for c in self.app.game.owned_cities()}
        self.city["values"] = tuple(self.cities)
        if self.city.get() not in self.cities:
            self.city.set(next(iter(self.cities), ""))
        city = self.cities.get(self.city.get())
        if not city:
            self.summary.set("主角目前没有直属城池。")
            return
        self.last.set(self.reports.get(city.address, ""))
        cities = tuple(self.cities.values())
        attacks = self.manager.attacks(cities)
        evacuation = self.manager.evacuation_orders(cities, attacks)
        reviews, strategy, counties = self.manager.strategy(cities, attacks)
        self.render(reviews[city.identifier], strategy, counties[city.identifier], reviews, attacks, evacuation)

    def render(self, r, strategy, counties, reviews, attacks, evacuation):
        city, plan = r.city, r.plan
        key = city.identifier
        border = strategy.borders[key]
        reserve, grain, missing = needs(city, r.troops)
        free = sum(not w.blocked for w in r.workers)
        names = {w.key: w.name for w in r.workers}
        target = {p.address: names[k] for k, p in plan.items() if p.address}
        current = {}
        strength = f"驻军缺 {missing:,} 人" if r.troops else "暂无正式驻军"
        self.summary.set(f"【{border.label}】治安 {city.values['治安']:.0f}/1000    资金 {city.values['资金']:,}（预留 {reserve:,}）"
                         f"    军粮 {city.values['军粮']:,}（目标 {grain:,}）    {strength}"
                         f"    可派 {free} 人 · 跳过 {len(r.workers)-free} 人")
        allocation = f"普通调任至少留 {strategy.floors[key]} 人"
        if strategy.lord_city in reviews:
            home = reviews[strategy.lord_city].city.name
            allocation += f"。夫人和待命武将集中到{home}，君主出城时按登记驻地集合"
        else:
            allocation += "。君主暂无可用的己方驻地，暂缓集中人员"
        self.staff.insert("", "end", values=(city.name, border.label,
                          f"可用及在途 {strategy.counts[key]} / 目标 {strategy.goals[key]}",
                          f"{border.reason}。{allocation}"), tags=("plan",))
        if key in attacks:
            dest = evacuation.get(key)
            if dest:
                action, reason = f"撤往{dest.name}", "本城无可战守军，优先保全武将"
            elif key in evacuation:
                action, reason = "待处理", "本城无守军，战斗已开始或无直连的安全己方城"
            else:
                action, reason = "暂停普通调入", "本城有守军，保留目前防御安排"
            self.staff.insert("", "end", values=("攻城警报", attacks[key].description, action, reason),
                              tags=("wait",))
        outgoing = {}
        for move in strategy.moves:
            if key in (move.source, move.dest):
                self.staff.insert("", "end", values=(move.worker.name, reviews[move.source].city.name,
                                  "拟调往" + reviews[move.dest].city.name, move.reason), tags=("plan",))
                outgoing[move.worker.key] = move
        recruiter, candidates, recruitment_status = self.manager.recruitment(
            r, strategy.divided_groups | outgoing.keys())
        if recruiter and candidates:
            recruitment_status = f"候选优先 {candidates[0][2]}，游戏判定可行后才派人"
        self.staff.insert("", "end", values=("登庸", recruiter.name if recruiter and candidates else "—",
                                             "本城在野武将", recruitment_status), tags=("plan",))
        limit = self.manager.garrison_limit(city)
        if len(r.troops) >= limit:
            formation, reason, tag = "编制已满", "继续给缺兵部队征兵，满员后训练。", "plan"
        else:
            eligible, reason = self.manager.garrison_start(r, limit=limit)
            capacity = self.app.game._troop_limits()[0]
            form_money, form_grain = formation_budget(r.troops, capacity)
            form_alert, form_details = recruitment_shortages(city, form_money + MIN_FORMATION_PRICE, form_grain)
            formation, tag = ("复核可用编制", "plan") if eligible else ("暂缓组建", "wait")
            if form_alert:
                formation, tag = f"{form_alert} · 暂缓组建", "shortage"
                reason = f"增编一队的最低预算。{form_details}。{reason}"
        self.staff.insert("", "end", values=("正式驻军", f"{len(r.troops)}/{limit} 支", formation, reason),
                          tags=(tag,))
        recruit_alert, recruit_details = recruitment_shortages(city, reserve, grain)
        chiefs = {p.officer.key: p for p in counties if p.officer}
        private = self.manager.private_assignments(r, chiefs.keys() | outgoing.keys() | strategy.divided_groups)
        private_workers = {}
        private_modes = {1: "征兵", 2: "训练"}
        for assignment in private:
            t = assignment.troop
            title = f"私军 · {t.kind} #{t.identifier}"
            mode = private_modes.get(self.app.game.integer(t.address + 0x4C), "待命")
            actual = f"{t.officer or t.officer_id} · {mode}" if t.officer_id else "无人负责"
            if t.officer_id:
                current[t.officer_id] = f"{t.kind} · {mode}"
            worker = assignment.officer
            next_mode = private_modes.get(assignment.mode)
            proposed = next_mode or "—"
            if worker:
                proposed = f"{worker.name} · {next_mode}"
                private_workers[worker.key] = (f"{t.kind} · {next_mode}", assignment.reason)
            reason = (f"兵 {t.strength}/{t.capacity}，经验 {t.experience}/{t.experience_limit}，"
                      f"士气 {t.morale:.0f}/{t.morale_limit}。{assignment.reason}")
            self.staff.insert("", "end", values=(title, actual, proposed, reason),
                              tags=("wait" if next_mode and not (t.officer_id or worker) else "plan",))
        for t in r.troops:
            label = f"{t.kind} #{t.identifier}"
            mode = {1: "征兵", 2: "训练"}.get(r.modes[t.address], "待命")
            actual = f"{t.officer} · {mode}" if t.officer_id else "无人负责"
            if t.officer_id:
                current[t.officer_id] = f"{label} · {mode}"
            proposed = target.get(t.address)
            reason = (f"兵 {t.strength}/{t.capacity}，经验 {t.experience}/{t.experience_limit}，"
                      f"士气 {t.morale:.0f}/{t.morale_limit}，征兵{'开' if t.recruiting else '关'}、"
                      f"训练{'开' if t.training else '关'}")
            if proposed:
                proposed += " · " + ("征兵" if t.strength < t.capacity else "训练")
            elif not t.needs_training:
                proposed = "已满编满训"
            elif t.officer_id and not any(w.key == t.officer_id and not w.blocked for w in r.workers):
                proposed = "保留原负责人"
                reason += "，不打断已有任务"
            else:
                proposed = "待补人手"
                reason += "，人手优先保障更紧急岗位"
            tag = "wait" if proposed == "待补人手" else "plan"
            if t.strength < t.capacity and recruit_alert:
                proposed = f"{recruit_alert} · {proposed}"
                reason += "。征兵储备偏低。" + recruit_details
                tag = "shortage"
            self.staff.insert("", "end", values=(label, actual, proposed, reason), tags=(tag,))
        for d in r.districts:
            if d.manager:
                current.setdefault(d.manager, d.label)
        for w in sorted(r.workers, key=lambda w: (-plan[w.key].urgency if w.key in plan else 0, bool(w.blocked))):
            actual = JOBS.get(w.job, "未知岗位")
            if w.job in (1, 2):
                actual = current.get(w.key, actual + " · 未关联")
            post = plan.get(w.key)
            if w.key in outgoing:
                continue
            if w.key in chiefs:
                p = chiefs[w.key]
                proposed, reason = p.county.name + "县令", p.reason
            elif w.key in private_workers:
                proposed, reason = private_workers[w.key]
            elif w.blocked:
                actual = current.get(w.key, w.blocked) if w.blocked in ("私军", "负责私军") else w.blocked
                proposed, reason = "不调动", "保留原安排，排除在自动派工之外"
                if w.job in JOBS and w.job:
                    reason += "。原岗位为" + JOBS[w.job]
            elif post:
                score, basis = aptitude(w, post.skill)
                proposed, reason = post.title, f"{post.reason}。{basis}，基础适性 {score}，优先级 {post.urgency}"
            else:
                proposed = "待命" if w.job in (0, 1, 2) else "留任"
                reason = "优先岗位已有人负责，保留机动人手" if proposed == "待命" else "保留现有辅助分工"
            if w.key in strategy.transfer_notes:
                reason = strategy.transfer_notes[w.key] + "。" + reason
            if w.key in strategy.contacts:
                reason += "。亲友 " + strategy.contacts[w.key]
            faction = self.manager.affiliations.get(w.key)
            if faction:
                reason += "。英雄集结归属 " + self.manager.faction_names[faction]
            self.staff.insert("", "end", values=(w.name, actual, proposed, reason),
                              tags=("skip",) if w.blocked else ())
        for p in counties:
            v = p.county
            chief = names.get(v.chief, v.chief or "暂缺")
            budget = f"{FOCUS[v.focus]} {v.money}/月"
            if (v.money, v.focus) != (p.monthly, p.focus):
                budget += f" → {FOCUS[p.focus]} {p.monthly}/月"
            detail = f"人口 {v.population}、防御 {v.defence:.1f}。{p.reason}"
            self.sites.insert("", "end", values=(v.name + "县 · " + v.status, chief, budget, detail),
                              tags=("plan",))
        self.render_buildings(r, names, target)

    def render_buildings(self, r, names, target):
        catalog = self.manager.catalog
        choice = r.build
        if choice:
            name = catalog[choice.key]["name"]
            status = "仅规划 · " if not AUTO_CONSTRUCTION else ("暂缓 · " if choice.delay else "建议 · ")
            action = status + name
            reason = ("自动开工已暂停。" if not AUTO_CONSTRUCTION else "")
            reason += (choice.delay + "。" if choice.delay else "") + choice.reason
            self.sites.insert("", "end", values=(choice.district.label, "建造计划", action, reason),
                              tags=("wait" if choice.delay else "plan",))
        else:
            self.sites.insert("", "end", values=("建造计划", "—", "暂无新工程",
                              "没有同时满足用地、临街、数量限制和当前需求的空闲公共地块。"))
        for d in sorted(r.districts, key=lambda d: not d.projects):
            manager = names.get(d.manager, d.manager or "无人负责")
            planned = target.get(d.address)
            notes = []
            if planned and planned != manager:
                notes.append(f"拟派{planned}")
            progress = []
            counts = Counter(d.buildings)
            for i, (k, percent) in enumerate(d.projects):
                progress.append(("排队 " if i else "在建 ") + f"{catalog[k]['name']} {percent:.0f}%")
                counts[k] -= 1
                notes.append(self.history.get((r.city.address, d.address, k), catalog[k]["description"]))
            if not progress:
                notes.append(f"可用地块 {len(d.sites)}，商业 {d.levels[0]}/{d.limits[0]}，农业 {d.levels[1]}/{d.limits[1]}")
            notes.append("已有 " + ("、".join(catalog[k]["name"] + (f"×{n}" if n > 1 else "")
                                                for k, n in counts.items() if n) or "无"))
            self.sites.insert("", "end", values=(d.label, manager, "、".join(progress) or "无在建工程", "。".join(notes)))

    def toggle(self):
        if self.enabled.get():
            self.stop.clear()
            self.tick()
        else:
            self.cancel()

    def manage_now(self):
        if not self.manager or self.thread:
            return
        self.cancel_timer()
        self.stop.clear()
        self.tick(once=True)

    def cancel_timer(self):
        if self.timer is not None:
            self.frame.after_cancel(self.timer)
            self.timer = None

    def cancel(self):
        self.enabled.set(False)
        self.stop.set()
        self.cancel_timer()
        if self.thread:
            self.check.configure(state="disabled")
            self.progress.set("正在停止")
        else:
            self.progress.set("未开启 · 仅预览")

    def disconnect(self, *, closing=False):
        self.cancel()
        if self.thread and self.thread.is_alive():
            raise ValueError("正在结束本轮内政，请稍后再试。")
        if self.manager:
            for remote in (self.manager.remote, self.manager.construction_remote, self.manager.housing.remote):
                if closing:
                    remote.close()
                else:
                    remote.finish_pending()

    def tick(self, *, once=False):
        self.timer = None
        if not self.manager or self.thread or (not once and not self.enabled.get()):
            return
        start = monotonic()
        self.now_button.configure(state="disabled")
        self.progress.set("正在检查全部城市…")
        reports, history, errors = {}, {}, []
        manager = self.manager
        estate_goal = self.app.estate.goal.get()
        estate_notes = []
        housing_notes = []

        def run():
            enabled = lambda: not self.stop.is_set()
            try:
                manager.remote.finish_pending()
                cities = manager.game.owned_cities()
                notes = {city.identifier: [] for city in cities}
                attacks = manager.attacks(cities)
                evacuation = manager.evacuation_orders(cities, attacks)
                for city in cities:
                    if city.identifier not in evacuation or not enabled():
                        continue
                    dest = evacuation[city.identifier]
                    notes[city.identifier].append(attacks[city.identifier].description)
                    if not dest:
                        notes[city.identifier].append("无可自动执行的撤离路线，请查看警报")
                        continue
                    try:
                        moved, remaining = manager.evacuate(city, dest, enabled)
                        notes[city.identifier].append(f"正避险 · {len(moved)} 人撤往{dest.name}，暂缓派工")
                        if remaining:
                            notes[city.identifier].append("仍需处理 " + "、".join(remaining))
                    except (ValueError, OSError) as error:
                        errors.append(f"{city.name}撤离 · {error}")
                        notes[city.identifier].append(str(error))
                        if manager.remote.pending:
                            break
                try:
                    manager.construction_remote.finish_pending()
                except (ValueError, OSError) as error:
                    errors.append(str(error))
                for city in cities:
                    if not enabled() or manager.construction_remote.pending:
                        break
                    if city.identifier in attacks:
                        continue
                    try:
                        notice = manager.start_garrison(city, enabled)
                        if notice:
                            notes[city.identifier].append(notice)
                    except (ValueError, OSError) as error:
                        notes[city.identifier].append(str(error))
                        errors.append(f"{city.name}充实驻军 · {error}")
                if enabled() and not manager.construction_remote.pending:
                    try:
                        estate_notes.append(manager.manage_estates(estate_goal, enabled) or "本轮无符合条件的私人空地")
                    except (ValueError, OSError) as error:
                        estate_notes.append(str(error))
                        errors.append("私人地产 · " + str(error))
                cities = manager.game.owned_cities()
                if not cities:
                    return
                by_id = {c.identifier: c for c in cities}
                notes = {k: notes.get(k, []) for k in by_id}
                attacks = manager.attacks(cities)
                evacuation = manager.evacuation_orders(cities, attacks)
                _, strategy, counties = manager.strategy(cities, attacks)
                if not apply_transfers(manager, strategy, by_id, notes, errors, enabled):
                    return
                for city in cities:
                    if self.stop.is_set():
                        break
                    try:
                        records = notes[city.identifier]
                        if city.identifier in evacuation:
                            reports[city.address] = strftime('%H:%M:%S') + "  " + "。".join(
                                records or ["敌军来攻，无守军，暂停普通内政"])
                            continue
                        try:
                            records.extend(manager.govern_counties(city, cities, counties[city.identifier], enabled))
                        except (ValueError, OSError) as error:
                            records.append(str(error))
                            errors.append(str(error))
                            if manager.remote.pending:
                                raise
                        current = next((c for c in manager.game.owned_cities()
                                        if c.address == city.address and c.profile == city.profile
                                        and c.owner == city.owner), None)
                        if not current:
                            raise ValueError("城市归属变化，暂停派工。")
                        records.extend(manager.manage_private(current, enabled, strategy.divided_groups))
                        records.append(manager.manage(current, enabled, history))
                        recruitment = manager.manage_recruitment(current, enabled, strategy.divided_groups)
                        if recruitment:
                            records.append(recruitment)
                        reports[city.address] = strftime('%H:%M:%S') + "  " + "。".join(records)
                    except Exception as error:
                        reports[city.address] = f"{city.name} 暂停本轮管理。{error}"
                        errors.append(reports[city.address])
                        if manager.remote.pending:
                            break
            except Exception as error:
                errors.append(str(error))
            finally:
                if enabled() and not manager.remote.pending:
                    try:
                        housed = manager.housing.manage(enabled)
                        housing_notes.append(f"居住管理 · 安排 {len(housed)} 人同城入住" if housed
                                             else "居住管理 · 本轮无新增入住或换房")
                    except (ValueError, OSError) as error:
                        housing_notes.append(f"居住管理 · {error}")
                        errors.append(housing_notes[-1])

        def poll():
            if self.thread.is_alive():
                self.frame.after(120, poll)
                return
            self.thread = None
            self.check.configure(state="normal")
            self.now_button.configure(state="normal")
            if self.stop.is_set():
                self.progress.set("未开启 · 仅预览")
                return
            self.history.update(history)
            self.reports = reports
            self.app.estate.progress.set(" · ".join(estate_notes + housing_notes))
            try:
                if self.frame.winfo_ismapped():
                    self.refresh()
                if self.app.estate.frame.winfo_ismapped():
                    self.app.estate.refresh()
            except Exception as error:
                errors.append(str(error))
            if errors:
                self.app.status.set("自动内政 · " + errors[0])
            elif self.app.status.get().startswith("自动内政 · "):
                self.app.status.set("自动内政管理运行中。")
            self.progress.set(strftime("%H:%M:%S") + f"  已查 {len(reports)} 城" +
                              (f" · {len(errors)} 项异常" if errors else ""))
            if self.enabled.get():
                delay = max(1000, round(1000*(INTERVAL-(monotonic()-start))))
                self.timer = self.frame.after(delay, self.tick)

        self.thread = Thread(target=run, name="domestic", daemon=True)
        self.thread.start()
        self.frame.after(120, poll)
