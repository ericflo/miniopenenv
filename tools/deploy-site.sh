#!/bin/sh
# =============================================================================
# tools/deploy-site.sh — publish build/site/ to the gh-pages branch.
#
# WHAT THIS IS      The whole deployment. GitHub Pages is configured to serve
#                   the gh-pages branch from its root, so publishing is: build
#                   the site, put exactly those files on that branch, commit,
#                   push. No CI, no action, no token, no third party.
#
# WHAT THIS IS NOT  A release process. It touches one branch and never the one
#                   you are on: the work happens in a detached `git worktree`
#                   under build/, so an interrupted run cannot leave the tree
#                   you were editing on gh-pages with a half-copied site in it.
#
# IDEMPOTENT        Rerunning with no source change stages nothing, commits
#                   nothing and pushes nothing. The commit is the FULL content
#                   of build/site/ — files deleted from the site are deleted
#                   from the branch, because `git add -A` sees a wiped
#                   worktree, not an overlay.
#
#   sh tools/deploy-site.sh              build, commit, push
#   sh tools/deploy-site.sh --dry-run    everything except the push, and then
#                                        print the diffstat that would ship
#
# Exit status: 0 if the branch now matches build/site/ (or already did).
# =============================================================================

set -eu

DRY=0
REMOTE=${REMOTE:-origin}
BRANCH=${BRANCH:-gh-pages}
for arg in "$@"; do
    case "$arg" in
        --dry-run) DRY=1 ;;
        -h|--help) sed -n '3,25p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) printf 'deploy-site.sh: unknown argument: %s\n' "$arg" >&2; exit 2 ;;
    esac
done

cd "$(dirname "$0")/.."
ROOT=$(pwd)
SITE=$ROOT/build/site
WORK=$ROOT/build/gh-pages

say()  { printf '%s\n' "$*"; }
die()  { printf 'deploy-site.sh: %s\n' "$*" >&2; exit 1; }

git rev-parse --is-inside-work-tree >/dev/null 2>&1 || die 'not a git work tree'

# ---------------------------------------------------------------------------
# 1. Build. Never publish output somebody has not just regenerated and
#    link-checked: `make site` is build + site-check and fails on either.
# ---------------------------------------------------------------------------
say '--- building ---------------------------------------------------------'
make site
[ -f "$SITE/index.html" ] || die "$SITE/index.html is missing after \`make site\`"
[ -f "$SITE/wire.html" ] || die "$SITE/wire.html is missing after \`make site\`"

# .nojekyll: without it Pages runs the output through Jekyll, which silently
# drops every path beginning with an underscore. tools/site.py writes one; this
# is the check that it did, because the failure it prevents is invisible.
[ -f "$SITE/.nojekyll" ] || die "$SITE/.nojekyll is missing (Pages would run Jekyll)"

# ---------------------------------------------------------------------------
# 2. A worktree on the branch. Three cases: the branch is local, the branch is
#    only on the remote, or it does not exist anywhere yet and this is the
#    first deploy.
# ---------------------------------------------------------------------------
say '--- worktree ---------------------------------------------------------'
git worktree remove --force "$WORK" 2>/dev/null || true
rm -rf "$WORK"
git worktree prune          # `make clean` deletes build/, this forgets it

git fetch "$REMOTE" "$BRANCH" 2>/dev/null || true

if git show-ref --verify --quiet "refs/heads/$BRANCH"; then
    say "branch $BRANCH: local"
    git worktree add "$WORK" "$BRANCH" >/dev/null
elif git show-ref --verify --quiet "refs/remotes/$REMOTE/$BRANCH"; then
    say "branch $BRANCH: tracking $REMOTE/$BRANCH"
    git worktree add -b "$BRANCH" "$WORK" "$REMOTE/$BRANCH" >/dev/null
else
    say "branch $BRANCH: does not exist yet — creating it with no history"
    git worktree add --detach "$WORK" >/dev/null
    ( cd "$WORK" && git checkout --orphan "$BRANCH" >/dev/null 2>&1 \
                 && git rm -rq --cached . 2>/dev/null || true )
fi

cleanup() { cd "$ROOT"; git worktree remove --force "$WORK" 2>/dev/null || true; }
trap cleanup EXIT INT TERM

# ---------------------------------------------------------------------------
# 3. Replace the contents. Wipe first, so a page that no longer exists in
#    site/ stops existing on the branch. Everything except .git goes.
# ---------------------------------------------------------------------------
say '--- staging ----------------------------------------------------------'
find "$WORK" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
( cd "$SITE" && tar cf - . ) | ( cd "$WORK" && tar xf - )
[ -f "$WORK/.nojekyll" ] || die 'the copy lost .nojekyll'

cd "$WORK"
git add -A

if git diff --cached --quiet; then
    say "nothing changed — $BRANCH already matches build/site/"
    exit 0
fi

git --no-pager diff --cached --stat | tail -n 40
files=$(git diff --cached --name-only | wc -l | tr -d ' ')

# ---------------------------------------------------------------------------
# 4. Commit, and push unless this is a rehearsal.
# ---------------------------------------------------------------------------
src=$(cd "$ROOT" && git rev-parse --short HEAD)
msg="site: build from $src"

if [ "$DRY" -eq 1 ]; then
    say '--- dry run ----------------------------------------------------------'
    say "would commit $files file(s) to $BRANCH as: $msg"
    say "would run: git push $REMOTE $BRANCH"
    git reset -q
    exit 0
fi

git commit -qm "$msg"
say "committed $files file(s) to $BRANCH: $msg"
git push "$REMOTE" "$BRANCH"
say "pushed $BRANCH to $REMOTE — https://ericflo.github.io/miniopenenv/"
