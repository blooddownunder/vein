#!/bin/bash
# Queue a tested, signed draft on GitHub's native runners. A separate invocation
# approves the exact checksum list, after its draft has been reviewed.
set -euo pipefail
cd "$(dirname "$0")/.."
v=$(cat VERSION)
usage() {
    echo "Usage: tools/release.sh $v [--candidate DIR | --publish SHA256_OF_REVIEWED_SUMS]" >&2
    exit 2
}
[[ $v =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && ${1:-} == "$v" ]] || usage
action=draft approval=
if (( $# != 1 )); then
    [[ $# == 3 ]] || usage
    case $2 in
        --candidate)
            python3 tools/artifacts.py prepare "$3" --candidate
            exec python3 tools/artifacts.py verify "$3" --candidate ;;
        --publish)
            [[ $3 =~ ^[0-9a-f]{64}$ ]] || usage
            action=publish approval=$3 ;;
        *) usage ;;
    esac
fi
repo=blooddownunder/vein
[[ $(git branch --show-current) == main ]] || { echo "Release from main." >&2; exit 1; }
status=$(git status --porcelain --untracked-files=all)
[[ -z $status ]] || { echo "Commit and review the changes first. No release requested." >&2; exit 1; }
commit=$(git rev-parse HEAD)
[[ $(gh api "repos/$repo/commits/main" --jq .sha) == "$commit" ]] || { echo "Local HEAD and GitHub main differ." >&2; exit 1; }
if [[ $action == publish ]]; then
    echo "Approving publication of v$v at $commit with SHA256SUMS.txt digest $approval."
fi
run=$(gh api --method POST "repos/$repo/actions/workflows/release.yml/dispatches" \
    -f ref=main -F return_run_details=true -f "inputs[version]=$v" -f "inputs[commit]=$commit" \
    -f "inputs[action]=$action" -f "inputs[approval]=$approval" --jq .workflow_run_id)
[[ $run =~ ^[0-9]+$ ]] || { echo "Check https://github.com/$repo/actions before trying again." >&2; exit 1; }
echo "https://github.com/$repo/actions/runs/$run"
gh run watch "$run" --repo "$repo" --exit-status
if [[ $action == draft ]]; then
    echo "Verified draft ready. Review its files and the workflow summary before approving publication."
else
    echo "https://github.com/$repo/releases/tag/v$v"
fi
