#!/bin/sh
# Publish the current workspace as the private CI repository snapshot.
#
# The working copy here stays the source of truth; this script exports it into a
# throwaway tree, excluding build output and the captured device images, and
# force-pushes that snapshot so GitHub Actions always builds what is on disk.
#
#   AGE_CI_REPO=owner/name sh scripts/push-ci-snapshot.sh
set -eu

REPO=${AGE_CI_REPO:-LinLuoAino/age-el2}
SRC=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

rsync -a \
    --exclude '.git' \
    --exclude 'images' \
    --exclude 'kernel' \
    --exclude 'dist' \
    --exclude '.build' \
    --exclude '.DS_Store' \
    --exclude '__pycache__' \
    --exclude '*.o' \
    --exclude '*.d' \
    --exclude '*.elf' \
    --exclude '*.bin' \
    "$SRC/" "$WORK/"

cd "$WORK"
git init -q -b main
git add -A
git -c user.name='age-ci' -c user.email='age-ci@localhost' \
    commit -qm "snapshot: AGE EL2 module path"

if gh repo view "$REPO" >/dev/null 2>&1; then
    git remote add origin "https://github.com/$REPO.git"
    git push -qf origin main
    echo "pushed snapshot to $REPO (main)"
else
    gh repo create "$REPO" --private --source=. --remote=origin --push
    echo "created private repository $REPO and pushed the snapshot"
fi
