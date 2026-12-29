#!/usr/bin/env bash
# Shows one window of the Mac in a window on this machine, streamed over ssh (no extra service on the Mac).
# The Mac needs someone logged in at its screen, and the ssh login needs the Screen Recording permission.
# Usage: tools/mac-view.sh [part of the program or window name, default "viewer"] [frames per second, default 8]
#        tools/mac-view.sh --list     lists the windows the Mac has open
set -euo pipefail
cd "$(dirname "$0")/.."
set -a
. "Non Commited Files/mac.env"
set +a
name=${1:-viewer}
fps=${2:-8}
tool='$HOME/.me-winid'
ssh_opts=(-o ConnectTimeout=8 -o BatchMode=yes)

# A small program on the Mac that prints the id of the largest window whose program or title contains the name.
src=$(mktemp --suffix=.c)
trap 'rm -f "$src"' EXIT
cat >"$src" <<'C'
#include <ApplicationServices/ApplicationServices.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void text(CFDictionaryRef d, CFStringRef key, char *out, size_t n) {
    out[0] = 0;
    CFStringRef s = CFDictionaryGetValue(d, key);
    if (s) CFStringGetCString(s, out, (CFIndex)n, kCFStringEncodingUTF8);
}

int main(int argc, char **argv) {
    const char *want = argc > 1 ? argv[1] : "";
    int list_all = strcmp(want, "--list") == 0;
    CFArrayRef all = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    int best = 0;
    double best_area = 0;
    for (CFIndex i = 0; all && i < CFArrayGetCount(all); i++) {
        CFDictionaryRef w = CFArrayGetValueAtIndex(all, i);
        int layer = 0, id = 0;
        CFNumberGetValue(CFDictionaryGetValue(w, kCGWindowLayer), kCFNumberIntType, &layer);
        CFNumberGetValue(CFDictionaryGetValue(w, kCGWindowNumber), kCFNumberIntType, &id);
        if (layer != 0) continue;
        CGRect r = CGRectZero;
        CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(w, kCGWindowBounds), &r);
        char owner[256], title[256], both[600];
        text(w, kCGWindowOwnerName, owner, sizeof owner);
        text(w, kCGWindowName, title, sizeof title);
        if (list_all) { printf("%d\t%s\t%s\t%dx%d\n", id, owner, title, (int)r.size.width, (int)r.size.height); continue; }
        snprintf(both, sizeof both, "%s %s", owner, title);
        for (char *c = both; *c; c++) *c = (char)tolower((unsigned char)*c);
        char lower[256];
        snprintf(lower, sizeof lower, "%s", want);
        for (char *c = lower; *c; c++) *c = (char)tolower((unsigned char)*c);
        double area = r.size.width * r.size.height;
        if (strstr(both, lower) && area > best_area) { best = id; best_area = area; }
    }
    if (!list_all) printf("%d\n", best);
    return 0;
}
C
if ! ssh "${ssh_opts[@]}" "$MAC_HOST" "test -x $tool" 2>/dev/null; then
    scp -q "${ssh_opts[@]}" "$src" "$MAC_HOST:.me-winid.c"
    ssh "${ssh_opts[@]}" "$MAC_HOST" "clang -O1 -framework ApplicationServices ~/.me-winid.c -o $tool" || { echo "The Mac could not build the window lookup." >&2; exit 1; }
fi
if [ "$name" = "--list" ]; then
    ssh "${ssh_opts[@]}" "$MAC_HOST" "$tool --list"
    exit 0
fi
id=$(ssh "${ssh_opts[@]}" "$MAC_HOST" "$tool '$name'")
if [ -z "$id" ] || [ "$id" = 0 ]; then
    echo "No window of the Mac matches \"$name\". Windows it has open (id, program, title, size):" >&2
    ssh "${ssh_opts[@]}" "$MAC_HOST" "$tool --list" >&2 || true
    echo "Nobody logged in at the Mac, or a locked screen, also shows an empty list." >&2
    exit 1
fi
pause=$(awk -v f="$fps" 'BEGIN { printf "%.3f", 1 / f }')
t=/tmp/me-view.$$.jpg
# One jpeg after the other on stdout, looking the window up again when it is closed and opened anew.
ssh -o BatchMode=yes -o ServerAliveInterval=10 "$MAC_HOST" \
    "trap 'rm -f $t' EXIT; id=$id; while :; do screencapture -x -o -l \$id -t jpg $t 2>/dev/null || id=\$($tool '$name'); [ -s $t ] && cat $t; rm -f $t; sleep $pause; done" |
    ffplay -loglevel error -window_title "Mac: $name" -fflags nobuffer -flags low_delay -f mjpeg -i -
