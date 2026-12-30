#!/bin/sh
# Print Markdown release notes with the commits since the previous v* tag.
# Usage: scripts/generate-changelog.sh TAG
# Set GITHUB_REPOSITORY=owner/repo to include a compare link.
set -eu

tag=${1:?usage: generate-changelog.sh TAG}

if ! git rev-parse -q --verify "refs/tags/$tag" >/dev/null; then
  echo "error: tag $tag not found" >&2
  exit 1
fi

repo=${GITHUB_REPOSITORY:-}
if [ -z "$repo" ]; then
  url=$(git remote get-url origin 2>/dev/null || true)
  case "$url" in
    git@github.com:*) repo=${url#git@github.com:}; repo=${repo%.git} ;;
    https://github.com/*) repo=${url#https://github.com/}; repo=${repo%.git} ;;
  esac
fi

prev=$(git describe --tags --abbrev=0 --match 'v*' "${tag}^" 2>/dev/null || true)

if [ -n "$prev" ] && [ "$prev" != "$tag" ]; then
  echo "## Changes since $prev"
  echo
  changes=$(git log --no-merges --reverse --pretty=format:'- %s (%h)' "$prev..$tag")
  if [ -n "$changes" ]; then
    printf '%s\n' "$changes"
  else
    echo '- No changes.'
  fi
  echo
  if [ -n "$repo" ]; then
    echo "**Full changelog**: https://github.com/$repo/compare/$prev...$tag"
  fi
else
  echo '## Changes'
  echo
  changes=$(git log --no-merges --reverse --pretty=format:'- %s (%h)' "$tag")
  if [ -n "$changes" ]; then
    printf '%s\n' "$changes"
  else
    echo '- No changes.'
  fi
fi
