#!/usr/bin/env bash
# Look for things that must not leave this machine: local paths, addresses, emails, secrets and the
# terms in "Non Commited Files/scan-patterns.txt". Covers tracked files (third_party excluded, it is
# upstream code) and every commit message, author and diff in the given range. The default range is
# what the remote main does not have yet; "--all" scans the whole history, as before publishing.
# Usage: tools/scan.sh [git revision range | --all]
set -uo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
range="${1:-origin/main..HEAD}"
status=0

generic='/home/[a-z]|/Users/[A-Za-z]|\b(10|192\.168|172\.(1[6-9]|2[0-9]|3[01]))\.[0-9]+\.[0-9]+(\.[0-9]+)?\b|[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[a-z]{2,}|BEGIN [A-Z ]*PRIVATE KEY|(api[_-]?key|secret|passw(or)?d|token)[ ]*[=:]'
local_patterns="Non Commited Files/scan-patterns.txt"
terms=""
if [ -f "$local_patterns" ]; then
    terms="$(paste -sd'|' "$local_patterns")"
else
    echo "warning: $local_patterns is missing; only the generic checks run" >&2
fi

report() {
    echo "$1"
    status=1
}

echo "tracked files"
files=$(git ls-files | grep -v '^third_party/' | grep -v '^THIRD_PARTY_NOTICES.md$')
for pattern in "$generic" "$terms"; do
    [ -n "$pattern" ] || continue
    hits=$(echo "$files" | xargs grep -n -I -i -E "$pattern" 2>/dev/null \
        | grep -v 'noreply.github.com' | head -20)
    [ -z "$hits" ] || report "$hits"
done

echo "commits ($range)"
messages=$(git log $range --format='%an <%ae>%n%cn <%ce>%n%B')
for pattern in "$generic" "$terms"; do
    [ -n "$pattern" ] || continue
    hits=$(echo "$messages" | grep -n -i -E "$pattern" | grep -v 'noreply.github.com' | head -10)
    [ -z "$hits" ] || report "$hits"
done
diff_hits=$(git log $range -p --format= -- . ':!third_party' ':!THIRD_PARTY_NOTICES.md' \
    | grep -E '^\+' | grep -v '^+++' | grep -i -E "${terms:-$generic}" | head -10)
[ -z "$diff_hits" ] || report "$diff_hits"

[ "$status" -eq 0 ] && echo "clean" || echo "findings above"
exit "$status"
