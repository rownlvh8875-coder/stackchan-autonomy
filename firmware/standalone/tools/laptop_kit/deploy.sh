#!/bin/bash
# deploy.sh COMMIT: put the firmware sources of one commit in place on the laptop.
# Run in .local/agent, for example with Git Bash. The next install builds that commit.
set -e
cd "$(dirname "$0")"
sha=$(git -C ../.. rev-parse --verify "$1^{commit}")
target=src/firmware/standalone
mkdir -p "$target"
git -C ../.. archive "$sha:firmware/standalone" | tar x -C "$target"
printf "%s" "$sha" > source-head.txt
find "$target/tools/laptop_kit" -maxdepth 1 -type f -exec cp {} . \;
echo "in place: $sha"
