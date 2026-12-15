"""The five games TeslaTech runs, as the console offers them and the pods
show them. `id` is what crosses the network; `garage` is whose garage and
ranks a game uses (Firestorm and Ultimate share one)."""

GAMES = [
    {"id": "redplanet", "name": "Red Planet", "short": "RED PLANET", "garage": "redplanet",
     "kind": "race", "colour": (214, 92, 38)},
    {"id": "rp4", "name": "Red Planet 4.0", "short": "RED PLANET 4.0", "garage": "rp4",
     "kind": "race", "colour": (232, 120, 40)},
    {"id": "bt3", "name": "BattleTech 3.0", "short": "BATTLETECH 3.0", "garage": "bt3",
     "kind": "mech", "colour": (90, 160, 220)},
    {"id": "firestorm", "name": "BattleTech: Firestorm", "short": "FIRESTORM", "garage": "firestorm",
     "kind": "mech", "colour": (230, 70, 40)},
    {"id": "ultimate", "name": "BattleTech: Ultimate", "short": "ULTIMATE", "garage": "firestorm",
     "kind": "mech", "colour": (200, 170, 80)},
]
BY_ID = {g["id"]: g for g in GAMES}


def game(gid):
    return BY_ID.get(gid)
