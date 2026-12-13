"""Same-city residence assignments for the player's household."""

from collections import Counter
from dataclasses import dataclass
import struct

from live import ACTIVE_ROSTER, OFFICER_MANAGER, PLAYER_STATE, PROFILE
from remote import RemoteRoutine


@dataclass(frozen=True)
class House:
    address: int
    city: str
    number: int
    capacity: int
    security: int
    comfort: int
    residents: tuple[str, ...]
    hired: int


@dataclass(frozen=True)
class Resident:
    key: str
    city: str
    spouse: bool


@dataclass(frozen=True)
class Placement:
    resident: Resident
    target: House
    source: House | None = None
    exchange: Resident | None = None


def assignments(houses, residents, housed_elsewhere=()):
    """Fill beds by household priority, keeping tenants housed during upgrades."""
    blocked = set(housed_elsewhere)
    counts = Counter(key for home in houses for key in home.residents)
    people = {p.key: p for p in residents if p.key not in blocked and counts[p.key] <= 1}
    ordered = sorted(houses, key=lambda h: (-h.security, -h.comfort, h.number, h.address))
    tenants = {h.address: list(h.residents) for h in houses}
    current = {key: h for h in houses for key in h.residents}
    result = []

    def free(home):
        return len(tenants[home.address]) + home.hired < home.capacity

    def move(person, target, source=None, exchange=None):
        result.append(Placement(person, target, source, exchange))
        if source:
            tenants[source.address].remove(person.key)
        if exchange:
            tenants[target.address].remove(exchange.key)
            tenants[source.address].append(exchange.key)
            current[exchange.key] = source
        tenants[target.address].append(person.key)
        current[person.key] = target

    for person in sorted(people.values(), key=lambda p: not p.spouse):
        source = current.get(person.key)
        local_source = source if source and source.city == person.city else None
        local = [h for h in ordered if h.city == person.city]
        for target in local:
            if local_source and target.security <= local_source.security:
                break
            if free(target):
                move(person, target, source)
                break
            if not person.spouse:
                continue
            replacement = local_source or next((h for h in local if h != target and free(h)), None)
            if not replacement:
                continue
            other = next((people[key] for key in reversed(tenants[target.address]) if key in people
                          and not people[key].spouse and people[key].city == target.city), None)
            if other:
                if local_source:
                    move(person, target, source, other)
                else:
                    move(other, replacement, target)
                    move(person, target, source)
                break
    return result


def residential(catalog, key):
    row = catalog.get(key)
    if not row or int(row["npcCapacity"]) <= 0:
        return False
    # Residential upgrades use type 0, but retain a chain to the original house.
    while row["baseBuilding"]:
        row = catalog[row["baseBuilding"]]
    return row["type"] == "2"


def security_and_comfort(game, definition, hires):
    comfort, security = struct.unpack("<ii", game.read(definition + 0x104, 8))
    # The same per-hire bonus and cap used by the game's estate row.
    f32 = lambda value: struct.unpack("<f", struct.pack("<f", value))[0]
    for hire in hires:
        model = game.pointer(hire + 0x10)
        grade = game.pointer(model + 0x18)
        level, training, count = struct.unpack("<iii", game.read(hire + 0x18, 12))
        divisor = game.integer(grade + 0x94)
        if divisor <= 0:
            raise ValueError("护院加成数据变化，请刷新住宅。")
        factor = f32(f32(1 + f32(level / 1200)) + f32(training / 12000))
        comfort += int(f32(int(game.integer(model + 0x38)*count/divisor) * factor))
        security += int(f32(int(game.integer(model + 0x3C)*count/divisor) * factor))
    return min(security, 1000), min(comfort, 1000)


def house_at(game, catalog, address, city):
    definition = game.pointer(address + 0x60)
    key = game.string(game.pointer(definition + 0x10)) if definition else ""
    if not residential(catalog, key):
        return None
    progress, total = struct.unpack("<ff", game.read(address + 0x44, 8))
    if total > progress:
        return None
    capacity = game.integer(definition + 0x100)
    hires = game.list(game.pointer(address + 0x58))
    security, comfort = security_and_comfort(game, definition, hires)
    residents = tuple(game.string(key) for key in game.list(game.pointer(address + 0x50)))
    return House(address, city, game.integer(address + 0x18), capacity, security, comfort, residents, len(hires))


def residency_routine():
    """Check live records on Unity's main thread, then change only the resident lists."""
    code = bytearray()
    targets = {}
    jumps = []

    def emit(hex_bytes):
        code.extend(bytes.fromhex(hex_bytes))

    def jump(op, label):
        emit(op)
        jumps.append((len(code), label))
        code.extend(bytes(4))

    emit("53 56 57 48 83 EC 20 48 89 CB")  # RBX is the context.
    emit("48 8D 4B 48 4C 8B 43 40")  # (address, expected value) pairs.
    targets["check"] = len(code)
    emit("48 8B 01 48 8B 51 08 48 39 10")
    jump("0F 85", "changed")
    emit("48 83 C1 10 49 FF C8")
    jump("0F 85", "check")
    emit("48 89 CE 48 8B 7B 38")  # RSI points to the placements, RDI is the count.
    targets["place"] = len(code)
    emit("48 83 7E 18 00")
    jump("0F 85", "swap")
    # Initialize the managed method metadata even if the estate UI has not opened.
    emit("48 8B 4B 20 FF 13 48 8B 43 20 4C 8B 00")
    emit("48 8B 0E 48 8B 56 10 FF 53 08")  # Add first, then release the old bed.
    emit("48 83 7E 08 00")
    jump("0F 84", "next")
    emit("48 8B 4B 28 FF 13 48 8B 43 28 4C 8B 00")
    emit("48 8B 4E 08 8B 56 20 FF 53 10")
    jump("E9", "next")
    targets["swap"] = len(code)
    emit("48 8B 4B 30 FF 13 48 8B 43 30 4C 8B 08")
    emit("48 8B 0E 8B 56 28 4C 8B 46 10 FF 53 18")
    emit("48 8B 43 30 4C 8B 08 48 8B 4E 08 8B 56 20 4C 8B 46 18 FF 53 18")
    targets["next"] = len(code)
    emit("48 83 C6 30 48 FF CF")
    jump("0F 85", "place")
    emit("31 C0 48 83 C4 20 5F 5E 5B C3")
    targets["changed"] = len(code)
    emit("B8 01 00 00 00 48 83 C4 20 5F 5E 5B C3")
    for offset, target in jumps:
        struct.pack_into("<i", code, offset, targets[target] - offset - 4)
    return bytes(code)


RESIDENCY = residency_routine()
LIST_METHODS = (0x2A25F0, 0x37ECB0, 0x42BB770, 0x42BD0A0,
                0x5FEE938, 0x5FEF0B8, 0x5FEF838)
# Idle/working at the station, research, and locally stationed private troops.
LOCAL_TASKS = (100, 107, 114)


class Housing:
    def __init__(self, game, catalog):
        self.game, self.catalog = game, catalog
        self.remote = RemoteRoutine(game)

    def _strings(self, address):
        return tuple(self.game.string(key) for key in self.game.list(address))

    def _person(self, officer, city=None):
        g = self.game
        key = g.pointer(officer + 0x30)
        profile = g.pointer(officer + PROFILE)
        position = g.pointer(officer + 0x200)
        task = g.pointer(officer + 0x290)
        if (not all((key, profile, position, task)) or g.pointer(profile + 0x10) != officer
                or g.integer(profile + 0x30) != 2 or g.read(officer + 0x1F8, 1) != b"\x00"
                or g.integer(position + 0x10) not in (0, 1) or g.integer(task + 0x10) not in LOCAL_TASKS):
            return "", ()
        station = g.string(g.pointer(profile + 0x40))
        if not station or (city and station != city) or g.string(g.pointer(position + 0x18)) != station:
            return "", ()
        fields = (officer + 0x30, officer + PROFILE, officer + 0x200, officer + 0x290, officer + 0x1F8,
                  profile + 0x10, profile + 0x30, profile + 0x40, position + 0x10, position + 0x18, task + 0x10)
        guards = tuple((field, g.pointer(field)) for field in fields)
        return station, guards

    def scan(self):
        g = self.game
        state = g.static(PLAYER_STATE)
        hero = g.pointer(state + 0x30)
        key = g.pointer(state + 0x28)
        if not hero or not key:
            raise ValueError("主角资料尚未读取。")
        profile = g.pointer(hero + PROFILE)
        if g.string(key) != g.string(g.pointer(hero + 0x30)) or not profile:
            raise ValueError("主角已变化，请刷新住户。")
        spouse_list = g.pointer(profile + 0x120)
        family_list = g.pointer(state + 0x38)
        travel_list = g.pointer(state + 0x40)
        owner_list = g.pointer(state + 0x60)
        list_fields = (spouse_list, family_list, travel_list, owner_list)
        if not all(list_fields):
            raise ValueError("家族或地产名单尚未载入。")
        guard_fields = (state + 0x28, state + 0x30, state + 0x38, state + 0x40, state + 0x60,
                        hero + PROFILE, profile + 0x120, *(ls + 0x18 for ls in list_fields))
        guards = tuple((field, g.pointer(field)) for field in guard_fields)
        spouses = self._strings(spouse_list)
        keys = dict.fromkeys((*spouses, *self._strings(family_list)))
        travelling = set(self._strings(travel_list)) | {g.string(key)}
        roster = g.dictionary(g.pointer(g.static(OFFICER_MANAGER) + ACTIVE_ROSTER), keys=keys)
        people = []
        for key in keys:
            if key not in roster or key in travelling:
                continue
            station, _ = self._person(roster[key][1])
            if station:
                people.append(Resident(key, station, key in spouses))
        cities = {address: key for key, (_, address) in g._city_directory().items()}
        owned = set(g.list(owner_list)) - {0}
        houses = []
        for building in owned:
            district = g.pointer(building + 0x10)
            if not district or g.integer(district + 0x34) != 2:
                continue
            city = cities.get(g.pointer(district + 0x20))
            if city and (house := house_at(g, self.catalog, building, city)):
                houses.append(house)
        residential_addresses = {home.address for home in houses}
        other = (owned | set(g.list(g.pointer(state + 0x70)))) - residential_addresses - {0}
        # Public residences may also have occupants before the estate UI is opened.
        for city in g.owned_cities():
            for district in g.list(g.pointer(city.address + 0x120)):
                if district:
                    other.update(b for b in g.list(g.pointer(district + 0x78))
                                 if b and b not in residential_addresses)
        elsewhere = set()
        for building in other:
            residents = g.pointer(building + 0x50)
            if residents and g.integer(residents + 0x18):
                elsewhere.update(self._strings(residents))
        return houses, people, elsewhere, roster, guards

    def _bed(self, house):
        g = self.game
        address = house.address
        fields = (address + 0x10, address + 0x44, address + 0x50, address + 0x58, address + 0x60)
        guards = {field: g.pointer(field) for field in fields}
        district, _, beds, hires, definition = guards.values()
        if not all((district, beds, hires, definition)):
            raise ValueError("住宅资料已变化，请刷新。")
        guards.update({field: g.pointer(field) for field in
                       (district + 0x20, beds + 0x18, hires + 0x18, definition + 0x100)})
        keys = self._strings(beds)
        capacity = g.integer(definition + 0x100) - g.integer(hires + 0x18)
        return beds, list(keys), capacity, guards

    def manage(self, enabled):
        self.remote.finish_pending()
        houses, people, elsewhere, roster, guards = self.scan()
        steps = assignments(houses, people, elsewhere)
        if not steps or not enabled():
            return []
        g = self.game
        guards = dict(guards)
        beds_by_house = {}
        city_addresses = g._city_directory()
        for house in {h for step in steps for h in (step.target, step.source) if h}:
            beds, occupants, capacity, identity = self._bed(house)
            district = identity[house.address + 0x10]
            if (identity[district + 0x20] != city_addresses[house.city][1]
                    or house_at(g, self.catalog, house.address, house.city) != house
                    or tuple(occupants) != house.residents or capacity != house.capacity - house.hired):
                raise ValueError("住宅或住户已变化，本轮暂停分房。")
            beds_by_house[house] = beds, occupants, capacity
            guards.update(identity)

        def person_key(person, city):
            officer = roster[person.key][1]
            station, local = self._person(officer, city)
            key = g.pointer(officer + 0x30)
            if station != city or g.string(key) != person.key:
                raise ValueError("分房人选已离开驻地。")
            guards.update(local)
            return key

        actions = []
        for step in steps:
            person, target, source, exchange = step.resident, step.target, step.source, step.exchange
            key = person_key(person, target.city)
            beds, tenants, capacity = beds_by_house[target]
            old_beds = old_index = new_index = exchange_key = 0
            if source:
                old_beds, old_tenants, _ = beds_by_house[source]
                old_index = old_tenants.index(person.key)
            if exchange:
                exchange_key = person_key(exchange, target.city)
                new_index = tenants.index(exchange.key)
                tenants[new_index] = person.key
                old_tenants[old_index] = exchange.key
            else:
                if len(tenants) >= capacity:
                    raise ValueError("目标住宅已满。")
                tenants.append(person.key)
                if source:
                    del old_tenants[old_index]
            actions.append(struct.pack("<6Q", beds, old_beds, key, exchange_key, old_index, new_index))
        context = struct.pack("<9Q", *(g.base + rva for rva in LIST_METHODS), len(actions), len(guards))
        context += b"".join(struct.pack("<QQ", addr, value) for addr, value in guards.items())
        context += b"".join(actions)
        if not enabled():
            return []
        if self.remote.execute_on_main(RESIDENCY, context):
            raise ValueError("住户或住宅已变化，本轮暂停分房。")
        if any(self._strings(beds) != tuple(occupants) for beds, occupants, _ in beds_by_house.values()):
            raise ValueError("未核实入住结果，请刷新住宅。")
        moved = {step.resident.key for step in steps}
        moved.update(step.exchange.key for step in steps if step.exchange)
        return sorted(moved)
