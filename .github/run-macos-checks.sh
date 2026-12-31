#!/usr/bin/env bash
# Runs the macOS checks (macos-checks.sh) of the commit checked out here on a Mac reached over ssh. With
# --report the result goes to GitHub as the commit status "macOS (arm64)".
#
# Usage: .github/run-macos-checks.sh [--report] <user@host>
#
# DAF_MAC_HOST can name the host instead. The commit is sent from here, so without --report it does not
# have to be on GitHub. The Mac needs key authentication, the command line tools, cmake (in PATH or
# ~/bin) and a user logged in at its desktop, because the tests open windows. Everything is written to
# ~/.cache/daf-checks there, and removed at the end apart from the lock file.
#
# This is not a self-hosted runner, and none should be added: the repository is public, and a workflow
# from a pull request could then run code on that Mac.
set -euo pipefail

repo=dusk-audio/DAF
context='macOS (arm64)'

usage() {
    echo "Usage: $0 [--report] <user@host>" >&2
    exit 2
}

die() {
    echo "error: $*" >&2
    exit 1
}

report=0
host=${DAF_MAC_HOST:-}
for argument in "$@"; do
    case "$argument" in
    --report) report=1 ;;
    -*) usage ;;
    *) host=$argument ;;
    esac
done
[ -n "$host" ] || usage

cd "$(dirname "${BASH_SOURCE[0]}")/.."
[ -z "$(git status --porcelain)" ] || die "commit the changes first: the checks run on a commit"
commit=$(git rev-parse HEAD)

# send_status <pending|success|failure|error> <description>. GitHub refuses more than 140 characters.
send_status() {
    local try
    [ "$report" = 1 ] || return 0
    # a minute without a connection must not cost a whole run
    for try in 1 2 3 4 5 6; do
        gh api --silent -X POST "repos/$repo/statuses/$commit" \
            -f state="$1" -f context="$context" -f description="${2:0:140}" && return 0
        [ "$try" = 6 ] || sleep 10
    done
    echo "error: could not send the status $1 to GitHub" >&2
    return 1
}

log=$(mktemp -t daf-macos-checks)
unfinished=0
trap '[ "$unfinished" = 0 ] || send_status error "The run was interrupted" || true' EXIT
trap 'exit 130' INT TERM

if [ "$report" = 1 ]; then
    gh api --silent "repos/$repo/commits/$commit" ||
        die "GitHub does not have $commit, or did not answer. Push it first"
    # The rule the workflows follow, so that a change to the documentation does not need the Mac.
    if [ "$(GITHUB_EVENT_NAME=push GITHUB_REF=branch GITHUB_SHA=$commit .github/code-changed.sh)" = code=false ]; then
        send_status success "Skipped: only documentation or editor configuration changed"
        exit 0
    fi
fi

# What runs on the Mac, with the commit's files on standard input. The lock goes away with the process that
# holds it, and what a run that was cut off has left behind goes with the next run.
#
# Dusk Studio's tests on the same Mac need the keyboard, so a run is refused while they are going. They do
# not look for this one: do not start them during a run.
read -r -d '' remote <<'REMOTE' || true
set -euo pipefail
claim=$(ls "$HOME"/.cache/dusk-regress/source-claim-* 2>/dev/null | head -n 1 || true)
if [ -n "$claim" ]; then
    echo "error: a Dusk Studio test run holds $claim. If none is going, 'scripts/regress.sh clean mac' there removes it"
    exit 75
elif pgrep -x DuskStudio >/dev/null; then
    echo "error: Dusk Studio is open on this Mac"
    exit 75
fi
cd "$HOME/.cache/daf-checks"
rm -rf run
mkdir -p run/make run/tmp
trap 'cd "$HOME" && rm -rf "$HOME/.cache/daf-checks/run"' EXIT
tar -x -f - -C run/make
cp -Rc run/make run/cmake
export PATH="$HOME/bin:$PATH" TMPDIR="$PWD/run/tmp/"

# A test that hangs prints nothing, and only a write shows that the connection is gone. This ends the whole
# process group when either happens, so that the Mac is free for the next run.
(
    trap '' PIPE
    while [ "$SECONDS" -lt 1800 ]; do
        sleep 10 </dev/null >/dev/null 2>&1
        echo . 2>/dev/null || kill -TERM 0
    done
    echo "error: stopped after 30 minutes"
    kill -TERM 0
) &
watch=$!

status=0
for suite in make cmake; do
    caffeinate -disu "run/$suite/.github/macos-checks.sh" "$suite" 2>&1 || status=1
done
kill "$watch"
exit "$status"
REMOTE

# In a function, which bash reads as a whole: an edit of this file while the checks run changes nothing.
run() {
    local start=$SECONDS status=0 minutes passed failed
    # lockf -t 0: a second run is refused at once, with exit status 75, rather than queued
    git archive "$commit" | ssh -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=8 "$host" \
        "mkdir -p ~/.cache/daf-checks && lockf -k -s -t 0 ~/.cache/daf-checks/lock bash -c $(printf %q "$remote")" \
        2>&1 | tee "$log" | { grep --line-buffered -E '^(@@|error:)' || true; } || status=$?
    minutes=$(((SECONDS - start + 30) / 60))

    passed=$(grep -c '^@@ pass' "$log" || true)
    failed=$(sed -n 's/^@@ FAIL \(.*\) (exit status .*/\1/p' "$log" | paste -s -d ';' - | sed 's/;/; /g')
    if [ "$status" = 0 ]; then
        echo "Passed: $passed steps in $minutes min"
        send_status success "$passed steps passed in $minutes min"
    elif [ -n "$failed" ]; then
        echo "error: failed: $failed. See $log" >&2
        send_status failure "Failed: $failed"
    elif [ "$status" = 75 ]; then
        echo "error: $host is busy with these checks or with Dusk Studio. Try again when that has ended" >&2
        send_status error "The Mac was busy with another run"
    else
        # no step failed: ssh could not connect, the connection was lost, or the time was up
        grep -vx '\.' "$log" | tail -n 5 >&2 || true
        echo "error: the checks did not run to the end (status $status). See $log" >&2
        send_status error "The checks did not run to the end"
    fi
    unfinished=0
    [ "$status" = 0 ] || exit 1
    exit 0
}

echo "Checking ${commit:0:12} on $host, log in $log"
unfinished=1
send_status pending "Running"
run
