#!/bin/bash
# Publish the local Mu-Silicium branch to t70-pro-multi-os as ONE new commit
# on the public branch, with the Mac home folder name replaced by "you".
# The local history (and its home paths) never leaves this machine.
#
#   publish-mu-silicium.sh [--push]      (without --push it only prepares)
set -euo pipefail
repo=${MU_SILICIUM:-$HOME/OrbStack/builder/home/builder/teclast-t70pro/Mu-Silicium}
remote=https://github.com/t70-pro-multi-os/Mu-Silicium.git
branch=t70pro
user=$(basename "$HOME")
cd "$repo"
[ -z "$(git status --porcelain --ignore-submodules=dirty)" ] || { echo "Commit the work first" >&2; exit 1; }
git fetch -q "$remote" "+refs/heads/main:refs/remotes/public/main"
if git fetch -q "$remote" "+refs/heads/$branch:refs/remotes/public/$branch" 2>/dev/null; then
  parent=$(git rev-parse "public/$branch")
  message="T70 Pro: update of $(date +%F)"
else
  parent=$(git merge-base HEAD public/main)
  message="T70 Pro: firmware, Windows drivers, install kit and Linux bring-up"
fi
index=$(mktemp); trap 'rm -f "$index"' EXIT
export GIT_INDEX_FILE=$index
git read-tree HEAD
# git grep exits 1 when no file names the user: not an error under pipefail.
{ git grep -l -a -z -e "$user" HEAD -- . || [ $? = 1 ]; } | while IFS= read -r -d '' entry; do
  path=${entry#HEAD:}
  mode=$(git ls-tree HEAD -- "$path" | awk '{print $1}')
  blob=$(git cat-file blob "HEAD:$path" | sed "s#/Users/$user#/Users/you#g; s#$user#you#g" | git hash-object -w --stdin)
  git update-index --cacheinfo "$mode,$blob,$path"
done
tree=$(git write-tree)
unset GIT_INDEX_FILE
if git grep -q -a -e "$user" "$tree" -- . || git ls-tree -r --name-only "$tree" | grep -q "$user"; then
  echo "The home folder name is still in the tree" >&2; exit 1
fi
# Each organization submodule commit must already be on that fork.
git ls-tree -r "$tree" | awk '$2 == "commit" {print $3, $4}' | while read -r sha path; do
  url=$(git config -f .gitmodules --get "submodule.$path.url")
  case $url in https://github.com/t70-pro-multi-os/*) ;; *) continue ;; esac
  found=
  for head in $(git ls-remote --heads "$url" | awk '{print $1}'); do
    git -C "$path" merge-base --is-ancestor "$sha" "$head" 2>/dev/null && { found=1; break; }
  done
  [ -n "$found" ] || { echo "$path $sha is not on $url yet" >&2; exit 1; }
  # Those forks are pushed as they are, so nothing rewrites the name there.
  if git -C "$path" grep -q -a -e "$user" "$sha" -- .; then
    echo "$path $sha names the home folder" >&2; exit 1
  fi
done
if [ "$tree" = "$(git rev-parse "$parent^{tree}")" ]; then echo "Nothing new to publish"; exit 0; fi
commit=$(printf '%s\n\nCo-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n' "$message" | git commit-tree "$tree" -p "$parent")
echo "public commit $commit (tree $tree, parent $parent)"
git diff --stat "$parent" "$commit" | tail -1
if [ "${1:-}" = --push ]; then
  git push "$remote" "$commit:refs/heads/$branch"
  git fetch -q "$remote" "+refs/heads/$branch:refs/remotes/public/$branch"
fi
