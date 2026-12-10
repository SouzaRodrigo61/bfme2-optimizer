import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIG_PATH = os.path.join(ROOT, "dist", "______edain_4k_perf.big")
OPT_EXE = os.path.join(ROOT, "dist", "bfme-optimizer.exe")

def read_big4(path):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:4] == b"BIG4", f"Invalid magic: {data[:4]}"
    total_size = struct.unpack_from("<I", data, 4)[0]
    num_files, first_off = struct.unpack_from(">II", data, 8)
    assert total_size == len(data), f"total_size mismatch: {total_size} != {len(data)}"

    pos = 16
    entries = {}
    names = []
    for _ in range(num_files):
        off, sz = struct.unpack_from(">II", data, pos)
        pos += 8
        end = data.index(b"\x00", pos)
        name = data[pos:end].decode("latin1")
        pos = end + 1
        assert off >= first_off and off + sz <= len(data), f"Out of bounds entry {name}"
        entries[name.lower()] = data[off:off + sz].decode("latin1")
        names.append(name.lower())

    assert names == sorted(names), f"BIG4 entries not sorted: {names}"
    return entries

def main():
    print("=== BFME2 Optimizer Offline Test Suite ===")
    assert os.path.exists(BIG_PATH), f"Missing {BIG_PATH}"
    assert os.path.exists(OPT_EXE), f"Missing {OPT_EXE}"

    entries = read_big4(BIG_PATH)
    assert len(entries) == 4, f"Expected 4 INI files, got {len(entries)}"
    print(f"  [ok] BIG4 structure valid ({len(entries)} sorted entries)")

    gd = entries["data\\ini\\gamedata.ini"]
    assert "FramesPerSecondLimit        = 30" in gd, "FramesPerSecondLimit must remain 30"
    assert "MaxPathfindCellsPerFrame            = 40000" in gd
    assert "MaxCellsFindPathLimit               = 30000" in gd
    assert "UseShadowVolumes            = No" in gd
    assert "UseShadowDecals             = No" in gd
    assert "UseBehindBuildingMarker     = No" in gd
    assert "MaxParticleCount      = 500" in gd
    assert "MaxTerrainTracks             = 10" in gd, "MaxTerrainTracks must be > 0 (D3DERR_INVALIDCALL guard)"
    assert "MaxTerrainTracks             = 0" not in gd
    assert "DefaultCameraMaxHeight         = 320.0" in gd
    print("  [ok] gamedata.ini invariants verified")

    ai = entries["data\\ini\\default\\aidata.ini"]
    assert "ForceIdleMSEC                  = 67" in ai
    assert "InfantryPathfindDiameter = 6" in ai, "Must keep Edain InfantryPathfindDiameter = 6"
    assert "MeleeApproachDist      = 48.0" in ai, "Must keep Edain MeleeApproachDist = 48.0"
    assert "MaxRecruitRadius               = 1200.0" in ai, "Must keep Edain MaxRecruitRadius = 1200.0"
    print("  [ok] aidata.ini invariants verified")

    sk = entries["data\\ini\\default\\skirmishaidata.ini"]
    assert "SpecialPowerActivationProbability    = 3 : 4" in sk
    print("  [ok] skirmishaidata.ini invariants verified")

    gl = entries["data\\ini\\gamelod.ini"]
    assert "MaxParticleCount=600" in gl
    assert "UseShadowVolumes=No" in gl
    assert "UseShadowDecals=No" in gl
    assert "MaxTankTrackEdges=15" in gl
    assert "ModelLOD = UltraHigh" in gl
    print("  [ok] gamelod.ini invariants verified")

    res = subprocess.run([OPT_EXE, "--help"], capture_output=True, text=True)
    assert res.returncode == 0, f"--help failed: {res.returncode}"
    assert "--doctor" in res.stdout
    print("  [ok] bfme-optimizer.exe --help verified")

    print("PASS: All offline BIG4 & optimizer tests passed!")

if __name__ == "__main__":
    main()
