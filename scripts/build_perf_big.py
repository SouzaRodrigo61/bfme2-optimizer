import struct

def read_big_entry(path, target):
    with open(path, "rb") as f:
        hdr = f.read(16)
        _, num_files, _ = struct.unpack(">III", hdr[4:16])
        for _ in range(num_files):
            off, sz = struct.unpack(">II", f.read(8))
            name_bytes = bytearray()
            while True:
                b = f.read(1)
                if not b or b == b"\x00":
                    break
                name_bytes.extend(b)
            name = name_bytes.decode("latin1", "ignore")
            if name.lower() == target.lower():
                f.seek(off)
                return f.read(sz)
    raise RuntimeError(f"{target} not found in {path}")

def write_big4(out_path, entries):
    entries = sorted(entries, key=lambda e: e[0].lower())
    header_size = 16 + sum(8 + len(n.encode("latin1")) + 1 for n, _ in entries)
    total_size = header_size + sum(len(d) for _, d in entries)
    with open(out_path, "wb") as f:
        f.write(b"BIG4")
        f.write(struct.pack("<I", total_size))
        f.write(struct.pack(">II", len(entries), header_size))
        cur_off = header_size
        for n, d in entries:
            f.write(struct.pack(">II", cur_off, len(d)))
            f.write(n.encode("latin1") + b"\x00")
            cur_off += len(d)
        for _, d in entries:
            f.write(d)

def patch_text(text, replacements):
    for old, new in replacements:
        assert old in text, f"Missing: {old}"
        text = text.replace(old, new, 1)
    return text

gamedata_raw = read_big_entry(r"C:\RotWK\__edain_data.big", r"data\ini\gamedata.ini").decode("latin1")
gamedata_patched = patch_text(gamedata_raw, [
    ("UseShadowVolumes            = Yes", "UseShadowVolumes            = No"),
    ("UseSimpleHordeDecals        = No", "UseSimpleHordeDecals        = Yes"),
    ("TerrainLODTargetTimeMS      = 45", "TerrainLODTargetTimeMS      = 33"),
    ("MaxParticleCount      = 2500", "MaxParticleCount      = 1200"),
    ("MaxFieldParticleCount = 30", "MaxFieldParticleCount = 15"),
    ("MakeTrackMarks               = Yes", "MakeTrackMarks               = No"),
    ("MaxTerrainTracks             = 100", "MaxTerrainTracks             = 10"),
    ("AnimationSharingCap              = 100", "AnimationSharingCap              = 60"),
    ("AnimationSharingFrameTolerance   = 5", "AnimationSharingFrameTolerance   = 8"),
    ("NetworkRunAheadSlack              = 10", "NetworkRunAheadSlack              = 15"),
    ("NetworkDisconnectTime             = 15000", "NetworkDisconnectTime             = 30000"),
    ("MaxPathfindCellsPerFrame            = 4000", "MaxPathfindCellsPerFrame            = 40000"),
    ("MaxCellsFindMeleeEngagementLocation = 50", "MaxCellsFindMeleeEngagementLocation = 100"),
    ("MaxCellsAdjustDestination           = 400", "MaxCellsAdjustDestination           = 800"),
    ("MaxCellsAdjustHordeMeleeDestination = 200", "MaxCellsAdjustHordeMeleeDestination = 400"),
    ("MaxCellsAdjustTargetDestination     = 400", "MaxCellsAdjustTargetDestination     = 800"),
    ("MaxCellsAdjustToPossibleDestination = 400", "MaxCellsAdjustToPossibleDestination = 800"),
    ("MaxCellsAdjustToMeleeDestination    = 400", "MaxCellsAdjustToMeleeDestination    = 800"),
    ("MaxCellsAdjustToNearestGroundCell   = 400", "MaxCellsAdjustToNearestGroundCell   = 800"),
    ("MaxCellsAdjustToNearestValidCell    = 400", "MaxCellsAdjustToNearestValidCell    = 800"),
    ("MaxCellsPatchPath                   = 2000", "MaxCellsPatchPath                   = 4000"),
    ("MaxCellsFindPathLimit               = 15000", "MaxCellsFindPathLimit               = 30000"),
    ("MaxCellsFindAttackPath              = 2500", "MaxCellsFindAttackPath              = 5000"),
    ("MaxCellsFindAttackPathSideways      = 2500", "MaxCellsFindAttackPathSideways      = 5000"),
    ("MaxCellsToExamineTowardsGoal        = 25000", "MaxCellsToExamineTowardsGoal        = 50000"),
])

aidata_raw = read_big_entry(r"C:\RotWK\__edain_data.big", r"data\ini\default\aidata.ini").decode("latin1")
aidata_patched = patch_text(aidata_raw, [
    ("StructureSeconds               = 100.0", "StructureSeconds               = 60.0"),
    ("TeamSeconds                    = 15", "TeamSeconds                    = 12"),
    ("TeamsWealthyRate               = 2.0", "TeamsWealthyRate               = 1.5"),
    ("GuardInnerModifierHuman        = 1.3", "GuardInnerModifierHuman        = 1.6"),
    ("GuardChaseUnitsDuration        = 2000", "GuardChaseUnitsDuration        = 1200"),
    ("GuardEnemyScanRate             = 600", "GuardEnemyScanRate             = 800"),
    ("GuardEnemyReturnScanRate       = 200", "GuardEnemyReturnScanRate       = 600"),
    ("AlertRangeModifier             = 2.5", "AlertRangeModifier             = 1.6"),
    ("AggressiveRangeModifier        = 4.5", "AggressiveRangeModifier        = 2.5"),
    ("MaxRecruitRadius               = 1200.0", "MaxRecruitRadius               = 1000.0"),
    ("ForceIdleMSEC                  = 200", "ForceIdleMSEC                  = 67"),
    ("SupplyCenterSafeRadius  = 450.0", "SupplyCenterSafeRadius  = 250.0"),
    ("RepulsedDistance = 60.0", "RepulsedDistance = 120.0"),
    ("InfantryPathfindDiameter = 6", "InfantryPathfindDiameter = 3"),
    ("VehiclePathfindDiameter  = 6", "VehiclePathfindDiameter  = 4"),
    ("RebuildDelayTimeSeconds = 30", "RebuildDelayTimeSeconds = 15"),
    ("MaxRetaliateDistance   = 550.0", "MaxRetaliateDistance   = 400.0"),
    ("MeleeApproachDist      = 48.0", "MeleeApproachDist      = 56.0"),
    ("MeleeApproachTolerance = 20.0", "MeleeApproachTolerance = 26.0"),
    ("FormationEnemyDistance   = 500.0", "FormationEnemyDistance   = 250.0"),
    ("FormationColumnWidth     = 60.0", "FormationColumnWidth     = 42.0"),
    ("FormationRowDepth        = 55.0", "FormationRowDepth        = 40.0"),
    ("FormationSquadSpacing    = 30.0", "FormationSquadSpacing    = 18.0"),
])

skirmish_raw = read_big_entry(r"C:\RotWK\__edain_data.big", r"data\ini\default\skirmishaidata.ini").decode("latin1")
skirmish_patched = patch_text(skirmish_raw, [
    ("SpecialPowerActivationProbability    = 1 : 2", "SpecialPowerActivationProbability    = 3 : 4"),
    # InfantryCombatChain: prioritize PIKEMAN (120) and ARCHER (120)
    ("TargetPriorityModifiers = 0 10 50.0 100.0 500.0 0.0 30.0 0.0 0.0 60.0 -1.0 -1.0 -1.0 -1.0",
     "TargetPriorityModifiers = 0 20 120.0 120.0 500.0 0.0 30.0 0.0 0.0 60.0 -1.0 -1.0 -1.0 -1.0"),
    # ArcherCombatChain: prioritize PIKEMAN (120) and INFANTRY (60) over chasing cavalry
    ("TargetPriorityModifiers = 100.0 0.0 10.0 0.0 -1.0 0.0 5.0 0.0 50.0 30.0 800.0 900.0 500.0",
     "TargetPriorityModifiers = 40.0 60.0 120.0 10.0 -1.0 0.0 5.0 0.0 50.0 30.0 800.0 900.0 500.0"),
    # HeroCombatChain: prioritize enemy HERO (220) instead of wandering after creeps
    ("TargetPriorityModifiers = 100.0 100.0 50.0 100.0 100.0 10.0 5.0 0.0 300.0 250.0 -1.0 -1.0 -1.0 -1.0",
     "TargetPriorityModifiers = 100.0 100.0 220.0 100.0 100.0 10.0 5.0 0.0 300.0 100.0 -1.0 -1.0 -1.0 -1.0"),
])

out_big = r"C:\Users\Rodrigo-Computador\orca\projects\bfme2-mod\dist\______edain_4k_perf.big"
write_big4(out_big, [
    (r"data\ini\gamedata.ini", gamedata_patched.encode("latin1")),
    (r"data\ini\default\aidata.ini", aidata_patched.encode("latin1")),
    (r"data\ini\default\skirmishaidata.ini", skirmish_patched.encode("latin1")),
])
print("Wrote", out_big, "gamedata=", len(gamedata_patched), "aidata=", len(aidata_patched), "skirmish=", len(skirmish_patched))
