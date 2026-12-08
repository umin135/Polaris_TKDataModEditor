# Builds data/effects/data.json -- every character's effect data asset (DA_CharacterEffect_<CODE>)
# and the effects it lists (effect id -> Niagara system / blueprint), read from the game through
# the FModel MCP server (FModel-mcp fork, Settings -> General -> MCP Server, 127.0.0.1:44551,
# with TEKKEN 8 loaded). The editor shows this list read-only in the UE Data window and uses
# "path" as the default effect.json data_asset when a moveset is extracted.
#
# Usage: python generate_data.py [mcp_url]
# version.json is NOT touched -- bump it by hand when publishing a new data.json.
import json
import os
import re
import sys
import urllib.request

URL = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:44551/mcp"
HDR = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
SKIP = {"template", "ball"}   # not character slots


def _post(body, sid=None):
    h = dict(HDR)
    if sid:
        h["Mcp-Session-Id"] = sid
    req = urllib.request.Request(URL, data=json.dumps(body).encode(), headers=h, method="POST")
    with urllib.request.urlopen(req, timeout=300) as r:
        sid = r.headers.get("Mcp-Session-Id") or sid
        raw = r.read().decode("utf-8", "replace")
        ctype = r.headers.get("Content-Type", "")
    if not raw.strip():
        return None, sid
    if "text/event-stream" in ctype:
        msgs = [json.loads(l[5:].strip()) for l in raw.splitlines() if l.startswith("data:") and l[5:].strip()]
        return next((m for m in msgs if m.get("id") == body.get("id")), msgs[-1] if msgs else None), sid
    return json.loads(raw), sid


class Mcp:
    def __init__(self):
        _, self.sid = _post({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {
            "protocolVersion": "2025-06-18", "capabilities": {},
            "clientInfo": {"name": "effects-db", "version": "1"}}})
        _post({"jsonrpc": "2.0", "method": "notifications/initialized"}, self.sid)
        self.n = 10

    def call(self, name, args):
        self.n += 1
        r, _ = _post({"jsonrpc": "2.0", "id": self.n, "method": "tools/call",
                      "params": {"name": name, "arguments": args}}, self.sid)
        if not r or "error" in r:
            raise RuntimeError(f"{name}: {r}")
        return "".join(c.get("text", "") for c in r["result"].get("content", []) if c.get("type") == "text")


def object_path(ref):
    """{"ObjectName": "NiagaraSystem'NS_X'", "ObjectPath": "/Game/a/NS_X.78"} -> ("/Game/a/NS_X", "NS_X").
    Paths are package paths, like the editor's cinematic/effect manifests."""
    if not ref:
        return None, None
    pkg = ref.get("ObjectPath", "").rsplit(".", 1)[0]
    m = re.search(r"'([^']+)'", ref.get("ObjectName", ""))
    name = m.group(1) if m else pkg.rsplit("/", 1)[-1]
    return pkg, name


def main():
    mcp = Mcp()
    found = json.loads(mcp.call("search_files", {"query": "DA_CharacterEffect_", "extension": "uasset", "limit": 500}))
    files = sorted(set(found["items"]))
    chars = {}
    for f in files:
        m = re.search(r"/DA_CharacterEffect_([A-Za-z0-9]+)\.uasset$", f)
        if not m:
            continue
        code = m.group(1).lower()
        if code in SKIP:
            continue
        pkg_vfs = f[:-len(".uasset")]
        pkg = "/Game/" + pkg_vfs.split("/Content/", 1)[1]
        folder = pkg.rsplit("/", 2)[-2]
        # Two packages for one code (e.g. rbt/ and RBT/): keep the lower-case folder, the
        # Polariswork convention the game builds for the original roster.
        if code in chars and folder != code:
            continue
        exports = json.loads(mcp.call("get_asset_json", {"path": pkg_vfs, "maxChars": 1000000}))
        da = next((e for e in exports if e.get("Type") == "PolarisCharacterEffectDataAsset"), None)
        if not da:
            print("skip (no data asset export):", f)
            continue
        effects = []
        for e in (da.get("Properties") or {}).get("CharacterEffect", []):
            v = e.get("Value") or {}
            ps, pname = object_path(v.get("ParticleAsset"))
            bp, bname = object_path(v.get("BluePrintAsset"))
            item = {"id": int(e["Key"]), "kind": "niagara" if ps else "blueprint" if bp else "none"}
            if ps or bp:
                item["name"] = pname or bname
                item["asset"] = ps or bp
            flags = [k for k, key in (("attach", "isAttachedCharacter"), ("mesh", "isGetMesh"),
                                      ("ui", "isDispUI"), ("opponent", "isGetAitePosition")) if v.get(key)]
            if flags:
                item["flags"] = flags
            effects.append(item)
        effects.sort(key=lambda x: x["id"])
        chars[code] = {"path": pkg, "effects": effects}
        print(f"{code}: {len(effects)} effects  {pkg}")

    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data.json")
    with open(out, "w", encoding="utf-8", newline="\n") as fp:
        json.dump({"characters": dict(sorted(chars.items()))}, fp, ensure_ascii=False, indent=1)
    print(f"{len(chars)} characters -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
