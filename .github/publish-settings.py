"""Publishes the settings description inside each packaged plugin to fusionfix.io, authenticated by the run's
GitHub Actions OIDC token (permissions: id-token: write). The site checks a release upload against the release's
asset, so a release upload runs after the assets were uploaded.

    python .github/publish-settings.py --channel release|dev --zips "bin/*.zip" --fixes A.B,C.D [--tags t1,t2]

--fixes: the plugin ids fusionfix.io uses; a plugin named <id>64.asi counts as <id>. A zip named <id>.zip wins when
several hold the same plugin. --tags: the releases of this run (release channel); without it every release of the
repository is searched for the zip's name, which must then be in one release only.
"""
import argparse, datetime, glob, hashlib, json, os, sys, urllib.error, urllib.request, zipfile


def tag_case(name):
    # rc.exe upper-cases resource names: EN -> en, PT-BR -> pt-BR
    parts = name.split("-")
    return "-".join([parts[0].lower()] + [p.upper() if len(p) == 2 else p.title() if len(p) == 4 else p for p in parts[1:]])


def from_pe(data):
    import pefile
    pe = pefile.PE(data=data)

    def resources(type_name):
        out = {}
        directory = getattr(pe, "DIRECTORY_ENTRY_RESOURCE", None)
        for t in directory.entries if directory else []:
            if t.name is None or str(t.name) != type_name:
                continue
            for n in t.directory.entries:
                for lang in n.directory.entries:
                    s = lang.data.struct
                    out[str(n.name) if n.name is not None else str(n.id)] = pe.get_data(s.OffsetToData, s.Size).decode("utf-8-sig")
        return out

    descriptions = resources("ASISETTINGS")
    if not descriptions:
        return None
    info = {}
    for fi in getattr(pe, "FileInfo", []):
        for entry in fi:
            for st in getattr(entry, "StringTable", []):
                info.update({k.decode(): v.decode() for k, v in st.entries.items()})
    return {
        "description": json.loads(next(iter(descriptions.values()))),
        "translations": {tag_case(k): json.loads(v) for k, v in resources("ASISETTINGS_TEXT").items()},
        "version": info.get("FileVersion", "").strip(),
        "buildTimeUtc": info.get("BuildTimeUtc", "").strip(),
    }


def github(path):
    request = urllib.request.Request("https://api.github.com" + path, headers={
        "Authorization": "Bearer " + os.environ["GH_TOKEN"], "Accept": "application/vnd.github+json", "User-Agent": "FusionFix-CI"})
    return json.load(urllib.request.urlopen(request))


def release_tags(wanted):
    # zip name -> the tags of the releases that hold it
    repo, out = os.environ["GITHUB_REPOSITORY"], {}
    if wanted:
        releases = []
        for t in wanted:
            try:
                releases.append(github(f"/repos/{repo}/releases/tags/{t}"))
            except urllib.error.HTTPError as e:
                print(f"release {t}: {e.code}")
    else:
        releases, page = [], 1
        while True:
            batch = github(f"/repos/{repo}/releases?per_page=100&page={page}")
            releases += batch
            if len(batch) < 100:
                break
            page += 1
    for r in releases:
        for a in r.get("assets", []):
            out.setdefault(a["name"], []).append(r["tag_name"])
    return out


def oidc_token():
    request = urllib.request.Request(os.environ["ACTIONS_ID_TOKEN_REQUEST_URL"] + "&audience=fusionfix.io",
                                     headers={"Authorization": "bearer " + os.environ["ACTIONS_ID_TOKEN_REQUEST_TOKEN"]})
    return json.load(urllib.request.urlopen(request))["value"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--channel", choices=["release", "dev"], required=True)
    parser.add_argument("--zips", required=True)
    parser.add_argument("--fixes", required=True)
    parser.add_argument("--tags", default="")
    args = parser.parse_args()
    fixes = set(f for f in args.fixes.split(",") if f)
    wanted = [t for t in args.tags.split(",") if t]
    sha = os.environ["GITHUB_SHA"]
    # A plugin without a BuildTimeUtc in its version resource: this run's time stands for its build time
    now = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    tags = release_tags(wanted) if args.channel == "release" else {}

    zips = sorted(set(p for pattern in args.zips.split() for p in glob.glob(pattern)))
    found = {}   # id -> (zip, plugin)
    for zip_path in zips:
        with zipfile.ZipFile(zip_path) as z:
            for name in z.namelist():
                base = name.rsplit("/", 1)[-1]
                if not base.lower().endswith(".asi"):
                    continue
                fix = base[:-4]
                if fix not in fixes and fix.endswith("64") and fix[:-2] in fixes:
                    fix = fix[:-2]
                if fix not in fixes:
                    continue
                exact = os.path.basename(zip_path) == fix + ".zip"
                if fix in found and not exact:
                    continue
                plugin = from_pe(z.read(name))
                if plugin:
                    found[fix] = (zip_path, plugin)

    token = oidc_token()
    failed = 0
    for fix, (zip_path, plugin) in sorted(found.items()):
        asset = os.path.basename(zip_path)
        tag = None
        if args.channel == "release":
            held = tags.get(asset, [])
            if len(held) != 1:
                print(f"{fix}: {asset} is in {len(held)} releases{' (' + ', '.join(held) + ')' if held else ''}; not published")
                continue
            tag = held[0]
        data = open(zip_path, "rb").read()
        body = {
            "fix": fix, "channel": args.channel, "version": plugin["version"] or tag or sha[:7],
            "buildTimeUtc": plugin["buildTimeUtc"] or now, "sha": sha,
            "asset": {"name": asset, "sha256": hashlib.sha256(data).hexdigest(), "size": len(data)},
            "settings": {"format": 1, "description": plugin["description"], "translations": plugin["translations"]},
        }
        if tag:
            body["tag"] = tag
        request = urllib.request.Request("https://fusionfix.io/api/publish/settings", data=json.dumps(body).encode(), method="POST",
                                         headers={"Authorization": "Bearer " + token, "Content-Type": "application/json", "User-Agent": "FusionFix-CI"})
        try:
            print(f"{fix}: {urllib.request.urlopen(request).read().decode()}")
        except urllib.error.HTTPError as e:
            print(f"{fix}: {e.code} {e.read().decode()}", file=sys.stderr)
            failed += 1
    missing = sorted(fixes - set(found))
    if missing:
        print(f"no description found for: {', '.join(missing)}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
