#!/usr/bin/env python3
"""GitHub Actions gate for Vein drafts. Never replace a tag or an existing release."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

from artifacts import DOWNLOADS, METADATA, ROOT, VERSION, digest, metadata, require


REPO = "blooddownunder/vein"
API = f"repos/{REPO}"
TAG = f"v{VERSION}"
WORKFLOW = f"{REPO}/.github/workflows/release.yml"


def api(endpoint, *fields):
    return json.loads(subprocess.check_output(["gh", "api", API + endpoint, *fields]))


def release():
    rows = api("/releases?per_page=100")
    matching = [r for r in rows if r["tag_name"] == TAG]
    require(len(matching) <= 1, f"Multiple releases found for {TAG}")
    return matching[0] if matching else None


def release_notes():
    notes = (ROOT / "docs" / "RELEASE.md").read_text()
    require(notes.startswith(f"# Vein Remote {VERSION}\n"), "Update docs/RELEASE.md first")
    return notes


def check_source(commit):
    require(api("/commits/main")["sha"] == commit, "main has moved; review the new commit first")
    require(not any(r["ref"] == f"refs/tags/{TAG}" for r in api(f"/git/matching-refs/tags/{TAG}")),
            f"Tag {TAG} exists; refusing to replace it")


def preflight(action, approval, commit):
    env = os.environ
    require(env.get("GITHUB_REPOSITORY") == REPO and env.get("GITHUB_EVENT_NAME") == "workflow_dispatch" and
            env.get("GITHUB_REF") == "refs/heads/main" and env.get("GITHUB_WORKFLOW_REF") == WORKFLOW + "@refs/heads/main",
            "Use the release workflow on the project's main branch")
    require(re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", VERSION) and VERSION == env.get("EXPECTED_VERSION"),
            "Version differs from the requested release")
    require(re.fullmatch("[0-9a-f]{40}", commit) and commit == env.get("GITHUB_SHA") == env.get("EXPECTED_COMMIT"),
            "Source commit differs from the reviewed revision")
    require(action in ("draft", "publish") and action == env.get("RELEASE_ACTION"), "Unexpected release action")
    require((action == "draft" and not approval) or (action == "publish" and re.fullmatch("[0-9a-f]{64}", approval)),
            "Publishing requires the SHA256SUMS.txt digest of a reviewed draft")
    release_notes()
    check_source(commit)
    row = release()
    if action == "publish":
        require(row and row["draft"] and row["target_commitish"] == commit, "No draft for this exact commit")
    else:
        require(row is None, f"Release or draft {TAG} already exists")


def identity(row):
    # Download counts can increase while we check a release.
    return sorted((a["name"], a["id"], a["size"], a["state"], a.get("digest")) for a in row["assets"])


def check_notes(row):
    require(not row["prerelease"] and row["name"] == f"Vein Remote {VERSION}" and
            (row["body"] or "").replace("\r\n", "\n").strip() == release_notes().strip(),
            "The release title, notes or channel differ from the reviewed source")


def readback(row, commit, expected):
    require(row and row["draft"] and row["tag_name"] == TAG and row["target_commitish"] == commit,
            "Wrong draft version or target")
    check_notes(row)
    files = {a["name"]: a for a in row["assets"]}
    require(len(files) == len(row["assets"]) and files.keys() == DOWNLOADS | METADATA, "Draft asset list is wrong")
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        for name, asset in files.items():
            require(asset["state"] == "uploaded" and asset["size"] > 0, f"Incomplete upload: {name}")
            with (directory / name).open("xb") as f:
                subprocess.run(["gh", "api", f"{API}/releases/assets/{asset['id']}",
                                "-H", "Accept: application/octet-stream"], stdout=f, check=True)
            require((directory / name).stat().st_size == asset["size"], f"Truncated download: {name}")
            require(asset.get("digest") == "sha256:" + digest(directory / name), f"GitHub digest mismatch: {name}")
        require(metadata(directory, commit) == expected, "The download set differs from the approved checksums")
        subprocess.run(["gh", "attestation", "verify", directory / "SHA256SUMS.txt", "--repo", REPO,
                        "--signer-workflow", WORKFLOW, "--source-ref", "refs/heads/main", "--source-digest", commit,
                        "--deny-self-hosted-runners"], check=True)
    current = api(f"/releases/{row['id']}")
    require(all(current[k] == row[k] for k in ("draft", "target_commitish", "tag_name", "updated_at", "body", "name", "prerelease")),
            "The draft changed during verification")
    require(identity(current) == identity(row), "The draft files changed during verification")


def publish(commit, approval):
    row = release()
    readback(row, commit, approval)
    check_source(commit)
    result = api(f"/releases/{row['id']}", "--method", "PATCH", "-F", "draft=false")
    require(result["id"] == row["id"] and result["tag_name"] == TAG and not result["draft"] and
            result["target_commitish"] == commit, "Publication could not be confirmed")
    check_notes(result)
    require(identity(result) == identity(row), "Published files differ from the reviewed draft")
    require(api(f"/commits/{TAG}")["sha"] == commit, "Published tag does not match the reviewed source")
    print(result["html_url"])


def draft(commit):
    directory = ROOT / "build/public"
    sha = metadata(directory, commit)
    notes = release_notes()
    paths = [directory / name for name in sorted(DOWNLOADS | METADATA)]
    subprocess.run(["gh", "release", "create", TAG, "--repo", REPO, "--draft", "--target", commit,
                    "--title", f"Vein Remote {VERSION}", "--notes-file", "-", *paths], input=notes, text=True, check=True)
    row = release()
    readback(row, commit, sha)
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as summary:
        print(f"[Review the verified draft]({row['html_url']}) at `{commit}`.\n\n"
              "Inspect the packages and release notes. Publication needs a separate approval:\n\n"
              f"`./tools/release.sh {VERSION} --publish {sha}`\n\n"
              "TestFlight remains a separate submission. The encrypted iPhone build is in the run's artifacts.", file=summary)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("stage", choices=("preflight", "draft", "publish"))
    args = p.parse_args()
    action = os.environ.get("RELEASE_ACTION", "")
    approval = os.environ.get("RELEASE_APPROVAL", "")
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    preflight(action, approval, commit)
    if args.stage != "preflight":
        require(args.stage == action, "Cannot change the release action")
        if action == "draft":
            draft(commit)
        else:
            publish(commit, approval)
