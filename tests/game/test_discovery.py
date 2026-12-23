"""The active retail loader and read-only PE inspector must agree after hooks."""
import hashlib
import json
from pathlib import Path
import subprocess

from mml_game import ROOT


def test_bindings(g):
    folder = Path(g.tool("game_status")["game_dir"])
    sdk = g.call("sdk.capabilities")
    live = sdk["discovery"]
    port_only = {"loading_state", "loading_policy", "loading_read", "loading_model", "loading_prioritize",
                 "pacing_state", "pacing_policy"}
    driver = {"car_gearbox_state", "car_gearbox_set", "car_gearbox_provider"}
    g.check("only port loading and pacing are absent in the retail SDK",
            set(sdk["missing"]) == port_only and port_only.isdisjoint(sdk["functions"]) and
            driver.issubset(sdk["functions"]) and not sdk["missing_events"] and sdk["pointer_bytes"] == 4 and
            sdk["host_bytes"] == 8 + 4 * (len(sdk["functions"]) + len(port_only)) and
            "VEHICLE_CONTACT" in sdk["events"], sdk["missing"])
    g.check("recognized retail ABI before installing game hooks", live["compatible"] and
            live["machine"] == "x86" and live["layouts"]["game"] == g.build and
            not live["rejected"], live)
    g.check("portable save directory and no raw locations on the bridge",
            "save_dir" in sdk["functions"] and "locations" not in live and
            (folder / live["save_dir"]).is_dir(), live["save_dir"])
    name = live["modules"]["game"]
    if Path(name).name != name or not name.lower().endswith(".exe"):
        raise ValueError("unexpected game file")
    tool = Path(ROOT) / "build/x86/tools/MmlResolve.exe"
    disk = json.loads(subprocess.check_output([tool, "--detail", folder / name], timeout=30))
    entries = disk.pop("locations")
    rows = "".join(f"{key}\t{v['module']}\t{v['rva']}\t{v['witnesses']}\n"
                   for key, v in sorted(entries.items()))
    digest = hashlib.sha256(rows.encode("utf-8")).hexdigest()
    g.check("each live binding matches the installed code", len(entries) == live["resolved"]
            and live["bindings_sha256"] == digest, (len(entries), digest))
    g.check("module identities, layouts and cross-references agree",
            disk == dict(live, lookup_us=disk["lookup_us"]) and live["links"] > 0, live)
