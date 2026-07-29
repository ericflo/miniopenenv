#!/usr/bin/env python3
# =============================================================================
# interop/drift.py — the boundary question, asked from the Python side.
#
# WHAT THIS IS      For the seven reference files that produce the bytes this
#                   project replicates, a SAME / CHANGED verdict comparing the
#                   revision the corpus was captured at against the current
#                   upstream tip — one line each, with a reason. It is a report,
#                   not a gate: the reference is allowed to keep moving, and it
#                   moving is exactly the thing this asks about.
#
# WHAT THIS IS NOT  Part of `make check`, and it never can be. It reads a git
#                   checkout that `.gitignore` keeps out of this repository, and
#                   it `git fetch`es to learn where upstream is now — a network
#                   round trip. `make check` is hermetic on purpose; this is the
#                   opposite by design and SKIPS cleanly when the checkout is not
#                   there, exactly as `tools/interop.sh` does.
#
# WHY THE PIN AND THE VERSIONS ARE TWO DIFFERENT GUARDS. Every byte in
# tests/fixtures/reference-corpus.json came from one of two places: a file in the
# reference REPOSITORY, or a line of one of its DEPENDENCIES. The two drift on
# different clocks and are pinned by different keys:
#
#   dependencies   pinned by VERSION. `captured_with.packages` records six of
#                  them; `interop/requirements.txt` copies the pins; and
#                  `tools/interop.sh` refuses a venv that does not match. A
#                  pydantic that reworded a diagnostic is caught THERE.
#   repo files     pinned by REVISION. `captured_with.reference_revision` records
#                  the commit. Nothing watched whether the seven wire-bearing
#                  files had moved since — this script is that watch.
#
# Together they cover the whole corpus: the version guard for what the libraries
# emit, this for what the repo emits. Neither is a claim that our replication
# broke — tests/t_replay.c proves we still agree with the FOSSIL byte for byte,
# whatever upstream does today. Drift is situational awareness: it tells a
# maintainer which files to re-read before the next recapture, and no more.
#
# THE MANIFEST IS CURATED, AND WRONG IS BETTER THAN LONG. Seven files, each with
# a stated reason it bears wire. A file whose content cannot change a captured
# byte does not belong here; a file that can and is missing is a hole the byte
# diff would never show. The list is meant to be argued with, at the bottom of
# this file, in the open.
#
# THE ONE HARD ASSERTION — and the bug it exists because of. Every manifest path
# must RESOLVE AT THE PIN: `git cat-file -e <pin>:<path>` must succeed for all
# seven. This is the only thing that can make the script exit non-zero, and it is
# here because a prototype of it once printed a confident `CHANGED` for a file
# that had simply been RENAMED between the pin and upstream. The pin side came
# back empty, the diff called the whole target file "added", and the report
# lied. So: a path that does not resolve at the pin is a MANIFEST bug and fails
# loudly (fix the manifest); a path that resolves at the pin but is gone upstream
# is reported as MOVED or GONE with its new home when git can find it — never as
# a content CHANGED.
#
# RUN IT:   python3 interop/drift.py            (fetches, compares vs origin/HEAD)
#           DRIFT_TARGET=<ref> python3 …        (compare vs a specific ref/commit)
#           DRIFT_NO_FETCH=1 python3 …          (offline: use the refs on disk)
#           REF=/path/to/OpenEnv python3 …      (a checkout somewhere else)
#
# Exit status: 0 when it produced a report (including when files CHANGED — that
# is news, not failure) or skipped cleanly; 1 only when a manifest path does not
# resolve at the pin, i.e. the manifest itself is wrong.
# =============================================================================

import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

CORPUS = os.path.join(ROOT, "tests", "fixtures", "reference-corpus.json")
REF = os.environ.get("REF", os.path.join(ROOT, "reference", "OpenEnv"))

# --- the manifest ------------------------------------------------------------
# Seven files under src/openenv/core/env_server/. The whole of the reference
# REPOSITORY's contribution to the corpus flows through this directory: the HTTP
# surface, the body serializer, the field definitions, the MCP door and the
# route table that production mode hides. Each pair is (path, why it bears wire).
# The rationale for the boundary is at the bottom of this file.
MANIFEST = [
    (
        "src/openenv/core/env_server/http_server.py",
        "the HTTP surface: /reset /step /state /health /schema, every status "
        "line and header, and the three tools/list JSON-RPC branches "
        "(recapture.py cites :945-958, :1020-1025, :1034-1039)",
    ),
    (
        "src/openenv/core/env_server/serialization.py",
        "the response body: dumps observations with exclude={reward,done}, which "
        "is why the nested keys are ABSENT and the top-level ones present (:155-160)",
    ),
    (
        "src/openenv/core/env_server/types.py",
        "Action / Observation / State field names and defaults — the JSON keys "
        "themselves, and the shape /schema advertises",
    ),
    (
        "src/openenv/core/env_server/mcp_environment.py",
        "the MCP environment behaviour behind the agent door — what the tool "
        "surface answers when there is no FastMCP object in the process",
    ),
    (
        "src/openenv/core/env_server/mcp_types.py",
        "the MCP type shapes that serialise into the JSON-RPC replies on /mcp",
    ),
    (
        "src/openenv/core/env_server/route_config.py",
        "which routes exist in each ServerMode — production mode hides "
        "/reset /step /state, and the six 8903 cases turn on exactly that",
    ),
    (
        "src/openenv/core/env_server/exceptions.py",
        "the exception-to-HTTP-status mapping behind the 4xx bodies the corpus "
        "records (the tool door's 422, the 400s, the 404s)",
    ),
]


def git(*args, check=True):
    """Run git inside REF and return (rc, stdout). Never raises on a non-zero
    git rc unless check=True — callers that expect failure test rc themselves."""
    p = subprocess.run(
        ["git", "-C", REF, *args],
        capture_output=True,
        text=True,
    )
    if check and p.returncode != 0:
        sys.stderr.write(p.stderr)
        raise SystemExit("drift: git %s failed:\n%s" % (" ".join(args), p.stderr))
    return p.returncode, p.stdout


def resolves(rev, path):
    """True iff <rev>:<path> is an object in the repository."""
    rc, _ = git("cat-file", "-e", "%s:%s" % (rev, path), check=False)
    return rc == 0


def blob(rev, path):
    """The blob hash of <rev>:<path>, or None if it does not resolve."""
    rc, out = git("rev-parse", "%s:%s" % (rev, path), check=False)
    return out.strip() if rc == 0 else None


def short(rev):
    _, out = git("rev-parse", "--short", rev)
    return out.strip()


def skip(reason):
    print("drift: SKIP — %s" % reason)
    print("drift: to make it run:  sh interop/setup.sh")
    raise SystemExit(0)


def main():
    # --- the pin, read from the fossil, not typed here -----------------------
    try:
        with open(CORPUS) as f:
            corpus = json.load(f)
    except OSError as e:
        skip("cannot read the corpus at %s (%s)" % (CORPUS, e))
    pin = corpus["captured_with"]["reference_revision"]

    # --- the reference checkout ----------------------------------------------
    if not os.path.isdir(os.path.join(REF, ".git")):
        skip("no reference checkout at %s" % REF)

    # Everything below shells to git; a checkout that is somehow not a working
    # repository is a skip, not a crash.
    rc, _ = git("rev-parse", "--git-dir", check=False)
    if rc != 0:
        skip("%s is not a git repository" % REF)

    # --- refresh, so "current" means current ---------------------------------
    # The reason this needs the network. setup.sh leaves the checkout pinned AT
    # the corpus revision, so without a fetch the only ref on disk that could
    # differ from the pin is a stale origin/main. A fetch failure is a warning,
    # not a stop: offline, we compare against whatever the last fetch left.
    fetched = False
    if os.environ.get("DRIFT_NO_FETCH") != "1":
        rc, _ = git("fetch", "--quiet", "origin", check=False)
        fetched = rc == 0
        if not rc == 0:
            print("drift: note — git fetch failed; comparing against the refs "
                  "already on disk (run again online for the current tip)")

    # --- the compare target --------------------------------------------------
    # This is "the current reference" the pin is measured against. An explicit
    # DRIFT_TARGET or argv is used verbatim; otherwise the upstream default-branch
    # tip, tried through a small fallback chain because a fetch does not always
    # leave origin/HEAD set the way a full clone does.
    explicit = os.environ.get("DRIFT_TARGET") or (
        sys.argv[1] if len(sys.argv) > 1 else None)
    if explicit:
        candidates = [explicit]
    else:
        candidates = ["origin/HEAD", "origin/main", "main"]

    target = target_sha = None
    for cand in candidates:
        rc, out = git("rev-parse", "--verify", "--quiet", cand, check=False)
        if rc == 0:
            target, target_sha = cand, out.strip()
            break
    if target_sha is None:
        skip("compare target %s does not resolve in %s "
             "(unset DRIFT_NO_FETCH for a fetch, or set DRIFT_TARGET)"
             % (" / ".join(candidates), REF))

    # Is the pin itself in this checkout? If setup.sh ran it is; a fetch above
    # would have brought it if it were merely missing. Absent, we cannot compare.
    if not resolves(pin, MANIFEST[0][0]) and blob(pin, MANIFEST[0][0]) is None:
        rc, _ = git("cat-file", "-e", pin, check=False)
        if rc != 0:
            skip("the pin %s is not in this checkout (fetch, or re-run setup.sh)"
                 % pin[:12])

    # --- header --------------------------------------------------------------
    # left-right so the direction is honest: "behind" are commits the pin has
    # that the target does not, "ahead" the reverse. Upstream drift is `ahead`;
    # a target pointed into the past shows up as `behind` and not as a phantom 0.
    rc, lr = git("rev-list", "--left-right", "--count",
                 "%s...%s" % (pin, target_sha), check=False)
    print("drift: the reference wire boundary vs the corpus pin")
    print("  pin      %s   captured_with.reference_revision" % short(pin))
    print("  target   %s   %s%s" % (
        short(target_sha), target,
        "  (fetched)" if fetched else "  (on disk)"))
    if short(target_sha) == short(pin):
        print("  span     the target IS the pin; nothing can differ. Fetch, or "
              "set DRIFT_TARGET, to compare against upstream.")
    elif rc == 0 and len(lr.split()) == 2:
        behind, ahead = lr.split()
        print("  span     target is %s commit(s) ahead of the pin, %s behind"
              % (ahead, behind))
    print()

    # --- the one hard assertion: the manifest resolves at the pin ------------
    missing = [path for path, _ in MANIFEST if not resolves(pin, path)]
    if missing:
        print("  GUARD FAILED: manifest path(s) do not resolve at the pin —")
        print("  the manifest is wrong, and an unguarded diff would print a")
        print("  false CHANGED for each. Fix the path or its spelling:")
        for path in missing:
            print("    MISSING-AT-PIN  %s" % path)
        raise SystemExit(1)
    print("  guard: all %d manifest path(s) resolve at %s  ok"
          % (len(MANIFEST), short(pin)))
    print()

    # --- rename map, so a moved file is MOVED and not CHANGED -----------------
    # Computed once over the whole tree (a file can move OUT of the directory).
    # git prints `R<score>\told\tnew` for renames under -M.
    renames = {}
    rc, ns = git("diff", "-M", "--name-status", pin, target_sha, check=False)
    if rc == 0:
        for line in ns.splitlines():
            parts = line.split("\t")
            if parts and parts[0].startswith("R") and len(parts) >= 3:
                renames[parts[1]] = parts[2]

    # --- per path: SAME / CHANGED / MOVED / GONE -----------------------------
    counts = {"SAME": 0, "CHANGED": 0, "MOVED": 0, "GONE": 0}
    print("  path                                              verdict")
    for path, why in MANIFEST:
        pin_blob = blob(pin, path)
        tgt_blob = blob(target_sha, path)
        name = path[len("src/openenv/core/env_server/"):]

        if tgt_blob is not None and tgt_blob == pin_blob:
            verdict, reason = "SAME", "blob %s unchanged" % pin_blob[:8]
        elif tgt_blob is not None:
            # Both resolve, different content: a real content change.
            rc, stat = git("diff", "--shortstat", pin, target_sha, "--", path,
                           check=False)
            reason = stat.strip() if rc == 0 and stat.strip() else "content differs"
            verdict = "CHANGED"
        elif path in renames:
            verdict, reason = "MOVED", "-> %s" % renames[path]
        else:
            verdict, reason = "GONE", "deleted upstream (present at the pin)"

        counts[verdict] += 1
        print("    %-7s %-42s  %s" % (verdict, name, reason))
        print("            %s" % why)

    # --- summary -------------------------------------------------------------
    print()
    print("  %d SAME, %d CHANGED, %d MOVED, %d GONE"
          % (counts["SAME"], counts["CHANGED"], counts["MOVED"], counts["GONE"]))
    if counts["CHANGED"] or counts["MOVED"] or counts["GONE"]:
        print("  the wire boundary has drifted since the pin. This is not a")
        print("  failure — t_replay still agrees with the fossil byte for byte —")
        print("  it is a list of files to re-read before the next recapture.")
    else:
        print("  the wire boundary has not drifted since the pin.")
    # A report, not a gate: drift is expected and is exit 0. Only the manifest
    # guard above can fail the run.
    raise SystemExit(0)


if __name__ == "__main__":
    main()

# =============================================================================
# WHY THESE SEVEN, AND WHY NOT THE OBVIOUS OTHERS.
#
# The test is "can this file's content change a byte the corpus recorded?" Under
# src/openenv/core/env_server/ that is true of exactly the seven above and false
# of the rest: base_transforms.py, the two gradio_* files, interfaces.py,
# route_config's siblings _utils.py and __init__.py, and web_interface.py are the
# browser UI, the abstract base classes, and glue — none of them shape a
# captured byte. gradio_ui.py is the largest file in the directory and the corpus
# has never seen it answer.
#
# Files OUTSIDE this directory were considered and left out on purpose:
#
#   env_client.py           The corpus's REQUEST bytes are hand-built by
#                           interop/recapture.py over a raw socket, not by the
#                           reference client (it is WebSocket-only and would not
#                           have produced the `Connection: close` HTTP the
#                           capture needed). So the client does not bear any
#                           captured byte. It DOES bear the launcher path that
#                           interop/docker_launch.py exercises live — but that is
#                           a live oracle's job, not a fossil's.
#   cli/_validation.py      The conformance validator (oracle 1) READS our wire
#                           and grades it; it does not EMIT a captured byte. Its
#                           drift is a live question oracle 1 already asks every
#                           run, against the real thing, which is stronger than a
#                           diff could be.
#   the fastmcp package     Owns the MCP serialisations the repo refuses to
#                           forge. It is a dependency, pinned by VERSION in
#                           captured_with.packages and checked by interop.sh — the
#                           other half of the guard described in the banner, and
#                           the reason this file stops at the repository's edge.
# =============================================================================
