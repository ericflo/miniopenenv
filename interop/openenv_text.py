"""The framework-free half of the three shipped training adapters.

WHAT THIS IS. Everything a language model needs to play an OpenEnv server, with
no training framework anywhere in it. Read a manifest of name to base URL, ask
each server `GET /schema`, keep the ones a text model can play, and drive an
episode over a WebSocket. `interop/train_trl.py`, `interop/train_prime.py` and
`interop/train_tinker.py` are the framework halves and they all import this.

WHAT IT REPLACES. `docs/TRAINING.md` used to make a reader hand-write five
things before training anything: a table of ports and action fields, a Wordle
prompt, an action builder, a reset special case, and an episode-return sum. None
of the five is protocol. Four of them are on the wire and the fifth is one line
of arithmetic, so all five are here instead of in a walkthrough.

    manifest        the name and the base URL          `load_manifest`
    GET /schema     the action field and its prose     `describe`
    the observation the prompt, in `input_text`        `prompt_of`
    the reply       coerced onto the action field      `action_of`
    the episode     the sum of what the server paid    `Session.total`

A COMPLETION THE EPISODE CANNOT GO ON FROM SCORES ZERO AND ENDS IT. There are
two of them: a reply with nothing in it this can put on the action field, and an
action the environment ran and refused. Both are `Forfeit`, both are caught by
`Session.step`, and neither reaches a trainer as an exception. `Forfeit` says
what it is called and why nothing is substituted for the model's own reply.

NO BRANCH HERE NAMES AN ENVIRONMENT, AND NO CONSTANT HERE HOLDS A PORT. The
arcade is what this was measured against, not what it is for.

STANDARD LIBRARY ONLY, WHICH IS A REQUIREMENT AND NOT A HABIT. It runs in the
interop venv, in a trainer's venv, and in none. `make adapters` drives it with
whatever `python3` is on the machine, so a dependency here would turn the one
leg of that target which needs nothing into a leg that skips.

IT SPEAKS THE WEBSOCKET ITSELF, and the reason is WART-01: `POST /reset` is
stateless by design, so the instance is destroyed before the response is
written. Three HTTP steps against `dyna` leave `query_index` stuck at 2, and
three against `wordle` each report `guesses` 1. An episode needs `/ws`. The RFC
6455 client below is the same forty-odd lines `interop/exploit_battery.py` and
`interop/recapture.py` already carry, copied for the reason splitmix64 is copied
ten times under `arcade/`: a short thing read in place beats an import.

Usage, from the repository root, with `make arcade-up` already run:

    import openenv_text
    specs = openenv_text.describe_all(openenv_text.load_manifest())
    session = openenv_text.Session(specs["wordle"], seed=7)
    print(openenv_text.prompt_of(session.reset()))
    observation, reward, done = session.step("crane")
"""
import base64
import hashlib
import json
import os
import socket
import struct
import urllib.request

# The observation field that carries the whole decision as text. It is an
# ordinary field with a naming convention around it, and nothing announces it:
# `GET /schema` shows `observation.properties.input_text` on an environment that
# has one and does not on an environment that does not. The wire spec has never
# heard of it, which is the same position `arcade/connect4.c` takes about
# `legal_actions` — what an observation MEANS is the environment's business.
TEXT_KEY = "input_text"

# The protocol injects this into every action and observation schema, so it is
# in every `properties` map and no environment ever declared it. `describe`
# subtracts it before counting, and that subtraction is the whole of the
# action-field discovery rule.
META_KEY = "metadata"

# What `make arcade-up` writes, relative to the repository root. Every adapter
# takes it as a default and every one of them lets you say otherwise.
DEFAULT_MANIFEST = "build/rel/arcade.json"

# RFC 6455 section 1.3. The server hashes the key with it and returns the
# digest, which is how a client knows it reached a WebSocket and not a proxy
# that says 101 to everything.
_GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

# Long enough that a stalled server fails a smoke test instead of hanging it,
# and long enough that a loaded machine is not the reason a run dies.
_TIMEOUT = 20.0

# THE ONE ERROR CODE A MODEL CAN EARN. `src/proto/errors.c:181` spells this row
# "the application callback reported failure", it is non-terminal — the socket
# survives it — and it is what an environment answers when it ran and said no to
# the action: `col must be 0..6 and name a column that is not already full`.
# Every other code in that table is somebody else's fault. CAPACITY_REACHED is
# the trainer's concurrency, FACTORY_ERROR and SESSION_ERROR are the server's,
# INVALID_JSON and UNKNOWN_TYPE are this client's, and VALIDATION_ERROR means
# the action object `action_of` built does not fit the schema it was built from.
# Scoring any of those zero would turn a misconfigured run into a flat training
# curve, so this list has exactly one entry and the rest stay loud.
REFUSAL_CODE = "EXECUTION_ERROR"


class Forfeit(RuntimeError):
    """A completion the episode cannot go on from. It scores zero and ends it.

    `Session.step` catches this and returns `(observation, 0.0, True)`. It does
    NOT synthesize an action to keep the episode alive, and it does not fall
    back on the field's declared default: snake's `turn` defaults to 1, which is
    a legal move that can score well by luck, and a reward the model's own reply
    did not earn is the one thing this repository will not put in a training
    batch. Zero is the only number a forfeited step can honestly be worth.

    IT IS A SCORE AND NOT AN EXCEPTION, ANYWHERE A TRAINER CAN SEE. One bad
    completion in a batch of thousands must cost that rollout its return and
    nothing else. This is the behaviour this file names upstream's parser for
    not having, at `action_of` below, and it would be a poor thing to criticise
    and then ship.

    A `RuntimeError`, because that is already what this file's wire layer raises
    and a caller that catches broadly should not have to learn a second base.
    """


class Unparsed(Forfeit):
    """A model reply that cannot be coerced onto the environment's action field.

    Raised by `action_of` and by nothing else, before anything reaches the
    socket. An integer field and a reply with no digits in it is the whole of
    it: `connect4: no digits in 'let me think', and col is an integer`. The
    reply is quoted as `action_of` read it — the fence stripped, the whitespace
    gone — because that is what had no digits in it.
    """


class Refused(Forfeit):
    """An action the environment ran and said no to.

    The step reached the server, the server answered a `REFUSAL_CODE` frame
    instead of an observation, and the episode did not advance. `connect4` says
    no to a full column and `snake` to a turn outside 0..2 — both are in range
    for the JSON type and out of range for the game, which is a distinction only
    the environment can make. The socket survives it; the episode does not.
    """


def is_refusal(exc):
    """Whether the exception a step raised is the environment refusing it.

    FOR THE ADAPTER THAT DOES NOT STEP THROUGH `Session`. `interop/train_trl.py`
    hands upstream's own `GenericEnvClient` to upstream's own session adapter,
    and that client turns every error frame into one `RuntimeError` whose text
    is `Server error: <message> (code: <CODE>)`
    (`openenv/core/env_client.py:591-597` at the pinned `60ecc7b7`). The code is
    in the string and nowhere else, so this is a substring test rather than a
    field read, and it says so instead of hiding it behind a name.

    IF UPSTREAM RESPELLS THAT LINE THIS GOES BACK TO RAISING, which is the safe
    direction to drift in: a refused action becomes loud again, the way it is
    today, rather than a silent zero in a training batch.

    Pass it only the exception a step raised. A `RuntimeError` from somewhere
    else that happens to quote the code would be read the same way, and no such
    caller exists.
    """
    return isinstance(exc, Refused) or REFUSAL_CODE in str(exc)


class Spec:
    """What `GET /schema` says about one server, and nothing we assumed.

    Eight fields, six strings and two flags. It is small on purpose: it crosses
    a pickle boundary in `interop/train_tinker.py`, where `rl/types.py:322-328`
    states picklability as a requirement rather than a preference.
    """

    def __init__(self, name, base_url, title, field, field_type, field_doc,
                 required, text):
        self.name = name                  # the manifest key
        self.base_url = base_url          # the manifest value
        self.title = title                # the action schema's title
        self.field = field                # the one action property that is not metadata
        self.field_type = field_type      # its declared JSON type
        self.field_doc = field_doc        # its description, verbatim
        self.required = required          # whether the schema lists it under `required`
        self.text = text                  # whether the observation declares input_text

    def __repr__(self):
        return "Spec(%s at %s, %s: %s)" % (
            self.name, self.base_url, self.field, self.field_type)


# ---------------------------------------------------------------------------
# 1. The manifest, and what the wire says about each entry in it.
# ---------------------------------------------------------------------------


def load_manifest(path=DEFAULT_MANIFEST):
    """The name-to-base-URL object `make arcade-up` writes.

    It carries name and URL and nothing else. Not the action field, not the
    episode length, not the concurrency cap — those are the wire's or the
    trainer's, and a manifest that guessed them would be the hand-typed table
    this file exists to delete.

    A missing file raises `FileNotFoundError`, which is an `OSError`, which is
    what the callers catch to say `make arcade-up` writes it.
    """
    with open(path) as fh:
        manifest = json.load(fh)
    if not isinstance(manifest, dict):
        raise ValueError("%s: a manifest is an object of name to base URL" % path)
    for name, base_url in manifest.items():
        if not isinstance(base_url, str) or not base_url:
            raise ValueError("%s: %s has no base URL" % (path, name))
    return manifest


def describe(name, base_url, timeout=_TIMEOUT):
    """One `GET /schema`, read into a `Spec`.

    THE DISCOVERY RULE IS "THE ONE PROPERTY THAT IS NOT `metadata`". Every
    action schema on the wire has two properties, because the protocol injects
    `metadata` into all of them (`src/proto/validate.c:725-728`). Subtract it
    and exactly one is left, on all fourteen arcade servers and on the
    reference's own environments.

    IT RAISES ON ANY OTHER COUNT, rather than picking. An adapter that guessed
    which of two fields was the action would be guessing on every step of every
    episode, and the reward would still look like a number.
    """
    with urllib.request.urlopen(base_url.rstrip("/") + "/schema",
                                timeout=timeout) as fh:
        doc = json.load(fh)
    action = doc.get("action") or {}
    properties = action.get("properties") or {}
    fields = [key for key in properties if key != META_KEY]
    if len(fields) != 1:
        raise ValueError(
            "%s: the action schema has %d properties besides %s (%s), and a "
            "generic adapter cannot choose between them"
            % (name, len(fields), META_KEY, ", ".join(sorted(fields)) or "none"))
    field = fields[0]
    declared = properties[field]
    field_type = declared.get("type")
    if not isinstance(field_type, str):
        raise ValueError(
            "%s: the action field %s declares no JSON type, so there is no rule "
            "for coercing a reply onto it" % (name, field))
    observation = (doc.get("observation") or {}).get("properties") or {}
    return Spec(
        name=name,
        base_url=base_url,
        title=action.get("title") or "",
        field=field,
        field_type=field_type,
        field_doc=declared.get("description") or "",
        required=field in (action.get("required") or []),
        text=TEXT_KEY in observation,
    )


def describe_all(manifest, text_only=True):
    """Every entry described, in manifest order, minus the ones dropped.

    `text_only` keeps the environments a language model can actually play, and
    `playable` below is the whole predicate: the observation publishes
    `input_text`, so there is a prompt to send, and the action field's declared
    type is one `action_of` has a coercion rule for, so there is somewhere to
    put the answer. Both clauses are read off `GET /schema` and neither is a
    list of names.

    A DECLARED TYPE IS NOT A LANGUAGE. `connect4` renders a board, names the
    columns with room, and ends `Reply with one digit, the column to drop
    into` — a decision written in text, for a reader that answers in text. That
    the field it lands on is called `integer` says how the environment reads the
    answer, not who can write one. `action_of` takes the first run of digits out
    of the reply, which is the same coercion `_first_integer` has always done.

    THE FILTER IS STILL A FILTER AND IT IS NOT SILENT. An environment that
    publishes no `input_text`, or whose action field is a type there is no rule
    for, is dropped: this returns the survivors and the callers report by name
    what is missing from them, because a filtered-out environment is the one
    thing a reader is most likely to think they are training on.
    """
    kept = {}
    for name, base_url in manifest.items():
        spec = describe(name, base_url)
        if text_only and not playable(spec):
            continue
        kept[name] = spec
    return kept


def pick(names, index):
    """Which server a slot plays. One rule, so two adapters agree.

    The list is in manifest order and never in the order a flag typed it, so a
    seed names the same server on every run and in every adapter.
    """
    if not names:
        raise ValueError("no environments to pick from")
    return names[index % len(names)]


# ---------------------------------------------------------------------------
# 2. The prompt, the reply, and the reset.
# ---------------------------------------------------------------------------


def prompt_of(observation):
    """The whole decision as text: the observation's `input_text`, verbatim.

    IT CARRIES NO PROSE FALLBACK AND NEVER WILL. A fallback is how the per-env
    table grows back: one environment with no text gets a hand-written sentence,
    then two, and the table is a dictionary in a Python file instead of a table
    in a document. `describe_all` filtered on the schema before any session
    existed, so a raise here is a bug and should be loud.
    """
    text = observation.get(TEXT_KEY) if isinstance(observation, dict) else None
    if not isinstance(text, str) or not text:
        raise LookupError(
            "the observation carries no %s, so there is no prompt to send. "
            "describe_all(text_only=True) keeps only servers whose schema "
            "declares it." % TEXT_KEY)
    return text


def _unfence(reply):
    """A ``` fence off a reply, and the info string off the fence.

    Models wrap answers in fences whatever the prompt says. Nothing else about
    the reply is repaired: the environment scores replies, and repairing one
    past the wrapper it arrived in would be inventing the reward that follows.
    """
    text = reply.strip()
    if not text.startswith("```"):
        return text
    text = text[3:]
    end = text.rfind("```")
    if end >= 0:
        text = text[:end]
    # ```json — a bare word on the fence's own line is the language and never
    # the answer. The `rest` guard is what keeps a one-word reply on that line,
    # `crane` in a fence of its own, from being read as an info string.
    head, sep, rest = text.partition("\n")
    if sep and rest.strip() and head.strip().isalnum():
        text = rest
    return text.strip()


def _first_integer(text):
    """The first run of digits, with a leading minus if one is against it.

    ASCII digits only. `str.isdigit` is true of characters `int()` accepts and
    a schema did not mean, and an action field is not the place to be generous.
    """
    start = None
    for i, ch in enumerate(text):
        if "0" <= ch <= "9":
            if start is None:
                start = i - 1 if i > 0 and text[i - 1] == "-" else i
        elif start is not None:
            return text[start:i]
    return None if start is None else text[start:]


def _as_string(spec, text):
    """A string field takes the reply as it was typed, minus one pair of quotes.

    A model that answered `"crane"` meant crane. Everything past that goes
    unrepaired: the environment scores replies, and repairing one would be
    inventing the reward that follows it.
    """
    del spec
    if len(text) >= 2 and text[0] == '"' and text[-1] == '"':
        text = text[1:-1]
    return text


def _as_integer(spec, text):
    """An integer field takes the first run of digits, or the reply forfeits."""
    digits = _first_integer(text)
    if digits is None:
        raise Unparsed("%s: no digits in %r, and %s is an integer"
                       % (spec.name, text[:80], spec.field))
    return int(digits)


# THE COERCION RULES, AND THE FILTER'S SECOND CLAUSE, AS ONE OBJECT. `playable`
# asks this map whether a declared type has a rule and `action_of` asks it for
# the rule, so the set of environments kept and the set this file can answer for
# cannot come apart. Adding a rule for `number` or `boolean` would be a row
# here and nothing else.
COERCIONS = {"string": _as_string, "integer": _as_integer}


def playable(spec):
    """Whether these adapters can drive this environment. Both clauses are wire.

    A prompt to send — the observation declares `input_text` — and somewhere to
    put the answer, which is a declared action type `COERCIONS` has a rule for.
    Nothing here is a name and nothing here is a guess.
    """
    return bool(spec.text) and spec.field_type in COERCIONS


def action_of(spec, reply):
    """One model reply, as the action object the environment's schema declares.

    IT READS THE SCHEMA'S SHAPE, NOT ITS `required` LIST, and that is the whole
    difference from upstream's parser. `verifiers`' `parse_action` calls
    `json.loads` on the reply first and keeps the raw string only on a decode
    error (`taskset.py:51-66`), so a bare answer that parses as JSON arrives
    typed by JSON. `logic`'s entire answer alphabet is `{"0", "1"}` and both
    parse as integers, and a string field answers an integer with HTTP 422. So
    the bare path upstream offers is broken for 100% of that environment's
    answers. Here a string field gets the raw text, always, and a wrong answer
    scores zero instead of killing the episode.

    IT STILL RAISES, AND THE LAYER ABOVE IT STILL SCORES. There is no honest
    answer to "what action is this?" for a reply with nothing in it, so this
    function raises `Unparsed` rather than inventing one. `Session.step` catches
    it and forfeits the episode at zero. Keeping the raise here and the score
    there is what lets a caller that wants to know — a smoke test, a debugger —
    tell a reply the model got wrong from a reply that was never one, while a
    trainer sees a number either way.

    In order: strip a fence, strip whitespace, and send an object that already
    names the field unchanged. Otherwise coerce by the declared type.

    A type with no rule raises `LookupError` and not `Unparsed`, because it is
    not the model's failure and must not be scored as one. `describe_all`
    filtered on `playable` before any session existed, so it cannot happen to a
    spec this file handed out, and if it ever does it is a bug and it should be
    loud rather than a batch of zeros.
    """
    text = _unfence(reply)
    try:
        parsed = json.loads(text)
    except ValueError:
        parsed = None
    if isinstance(parsed, dict) and spec.field in parsed:
        return parsed
    coerce = COERCIONS.get(spec.field_type)
    if coerce is None:
        raise LookupError(
            "%s: no rule for coercing a reply onto a %s field, and %s is one. "
            "describe_all(text_only=True) keeps only the types there are rules "
            "for: %s." % (spec.name, spec.field_type, spec.field,
                          ", ".join(sorted(COERCIONS))))
    return {spec.field: coerce(spec, text)}


def reset_of(seed, difficulty):
    """Both keys, to every server, which is why no adapter carries a reset table.

    Measured against all fourteen arcade servers: every one accepts
    `{"seed": 7, "difficulty": 2, "episode_id": "x"}`, and the ten games and
    wordle return exactly the observation they return for `{"seed": 7}` alone.
    The four task servers return a different task, because `difficulty` is
    theirs and it means something. A conformant server ignores what it does not
    declare, so the surplus key costs nothing and the special case is gone.
    """
    return {"seed": int(seed), "difficulty": int(difficulty)}


# ---------------------------------------------------------------------------
# 3. The wire: an RFC 6455 client with no library behind it.
# ---------------------------------------------------------------------------


class _WS:
    """One WebSocket session against one environment server.

    A copy, not an import. `interop/exploit_battery.py:76-152` and
    `interop/recapture.py:146` carry the same forty lines, and the house answer
    to that is written down: a short thing read in place beats a dependency that
    has to be installed. This copy masks with fresh random bytes per frame,
    because two of these run at once inside one training batch.
    """

    def __init__(self, base_url, path="/ws", timeout=_TIMEOUT):
        host, port = _host_port(base_url)
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16))
        # RFC 3986 section 3.2.2: a host with a colon in it is an IPv6 literal
        # and the authority brackets it. `Host: ::1:8805` is not a header.
        authority = "[%s]:%d" % (host, port) if ":" in host else "%s:%d" % (host, port)
        request = (
            "GET %s HTTP/1.1\r\nHost: %s\r\n"
            "Upgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n"
            % (path, authority, key.decode())
        ).encode()
        self.sock.sendall(request)
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError("%s: the handshake closed early" % base_url)
            buf += chunk
        head = buf.split(b"\r\n\r\n")[0].decode("latin-1")
        if "101" not in head.splitlines()[0]:
            raise ConnectionError("%s: no upgrade: %s"
                                  % (base_url, head.splitlines()[0]))
        want = base64.b64encode(hashlib.sha1(key + _GUID, usedforsecurity=False).digest()).decode()
        if want.lower() not in head.lower():
            raise ConnectionError("%s: Sec-WebSocket-Accept mismatch" % base_url)
        self._rest = buf.split(b"\r\n\r\n", 1)[1]

    def send(self, obj):
        payload = json.dumps(obj).encode()
        mask = os.urandom(4)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        n = len(payload)
        header = b"\x81"
        if n < 126:
            header += bytes([0x80 | n])
        elif n < 65536:
            header += bytes([0x80 | 126]) + struct.pack("!H", n)
        else:
            header += bytes([0x80 | 127]) + struct.pack("!Q", n)
        self.sock.sendall(header + mask + masked)

    def _read(self, n):
        while len(self._rest) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("closed mid-frame")
            self._rest += chunk
        out, self._rest = self._rest[:n], self._rest[n:]
        return out

    def recv(self):
        _b0, b1 = self._read(2)
        n = b1 & 0x7F
        if n == 126:
            n = struct.unpack("!H", self._read(2))[0]
        elif n == 127:
            n = struct.unpack("!Q", self._read(8))[0]
        mask = self._read(4) if (b1 >> 7) else None
        data = self._read(n)
        if mask:
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        return data

    def call(self, kind, payload):
        """One frame out, one frame back. An observation, or a raise.

        THE ONE ERROR FRAME THAT IS A SCORE AND NOT A FAULT is `REFUSAL_CODE`'s:
        the environment ran, refused this action, and left the socket open. It
        raises `Refused`, which `Session.step` forfeits at zero. Every other
        error frame raises `RuntimeError` and keeps doing so, because a run that
        scored `CAPACITY_REACHED` as a zero would train on a flat line instead
        of telling its operator the concurrency is wrong.
        """
        self.send({"type": kind, "data": payload})
        message = json.loads(self.recv())
        if message.get("type") == "observation":
            return message["data"]
        data = message.get("data")
        if not isinstance(data, dict):
            data = {}
        if message.get("type") == "error" and data.get("code") == REFUSAL_CODE:
            raise Refused("%s refused: %s (%s)"
                          % (kind, data.get("message") or "no message",
                             REFUSAL_CODE))
        raise RuntimeError("expected an observation, got %s: %s"
                           % (message.get("type"),
                              json.dumps(message.get("data"))[:200]))

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def _host_port(base_url):
    """`http://127.0.0.1:8805` as a host and a port, with no URL parser.

    The manifest's values are written by `tools/arcade.sh` and read by these
    adapters, so the shape is `scheme://host:port` and a missing port is the
    scheme's default.
    """
    rest = base_url.split("://", 1)[-1].split("/", 1)[0]
    if rest.startswith("["):                       # a bracketed IPv6 literal
        host, _, tail = rest[1:].partition("]")
        port = tail.lstrip(":")
    else:
        host, _, port = rest.partition(":")
    if not port:
        port = "443" if base_url.startswith("https") else "80"
    return host, int(port)


class Session:
    """One episode against one server, over one WebSocket.

    THE SOCKET IS THE EPISODE. `POST /reset` is stateless by design (WART-01):
    the instance is destroyed before the response is written, so three HTTP
    steps against `dyna` all answer query 0. Everything here goes down `/ws`,
    where the server keeps the instance for the life of the connection.

    A server caps concurrent sessions — `--max-sessions`, eight by default — so
    `close()` is not tidiness. A session left open holds a slot, and the trainer
    that wanted it is refused with `CAPACITY_REACHED`.
    """

    def __init__(self, spec, seed, difficulty=2, episode_id=None):
        self.spec = spec
        self.seed = int(seed)
        self.difficulty = int(difficulty)
        self.episode_id = episode_id
        self.total = 0.0                  # the episode return, summed below
        self.steps = 0                    # what the SERVER graded, not what was sent
        self.done = False
        self.observation = None           # the last one the server sent
        self.forfeit = None               # the Forfeit that ended it, or None
        self._ws = None

    def reset(self):
        """Open the socket, start the episode, return the first observation.

        The socket opens HERE and not in `__init__`, so a `Session` that is
        built and then abandoned — a group whose rollout was cancelled before it
        ran — costs the server nothing and `close()` has nothing to do.
        """
        self.close()
        self._ws = _WS(self.spec.base_url)
        payload = reset_of(self.seed, self.difficulty)
        if self.episode_id is not None:
            payload["episode_id"] = self.episode_id
        frame = self._ws.call("reset", payload)
        self.total = 0.0
        self.steps = 0
        self.done = bool(frame.get("done"))
        self.observation = frame["observation"]
        self.forfeit = None
        return self.observation

    def step(self, reply):
        """One model reply, scored. Returns `(observation, reward, done)`.

        A FORFEIT SCORES ZERO AND ENDS THE EPISODE, AND NOTHING RAISES OUT OF
        HERE FOR IT. Two completions cannot be gone on from. `action_of` raises
        `Unparsed` before anything reaches the socket, and the server answers
        `Refused` to an action it ran and would not take. Both are `Forfeit`,
        both return `(the last observation, 0.0, True)`, and neither moves
        `steps` or `total` — the environment did not advance, so the episode is
        worth exactly what the server had already paid for it.

        THE REASON IT IS NOT AN EXCEPTION is that the caller is a training loop
        with thousands of rollouts in a batch. One completion that ends in a
        shrug should cost that rollout its return, not the batch. `self.forfeit`
        holds which one it was, so an adapter can log it and a smoke test can
        assert on it, and `action_of` still raises for anyone who calls it
        directly.

        THE DECLARED DEFAULT IS NOT USED AND MUST NOT BE. Snake's `turn`
        defaults to 1, which is a legal move; substituting it would let a reply
        with nothing in it score whatever going straight was worth, and that
        reward would train the model that a shrug is an answer.
        """
        if self._ws is None:
            raise RuntimeError("%s: step before reset" % self.spec.name)
        if self.forfeit is not None:
            # The episode ended on the forfeit. A caller that kept stepping —
            # a rollout hook that cleared a stop reason — must not advance a
            # game the adapter above it has already finished scoring.
            return self.observation, 0.0, True
        try:
            action = action_of(self.spec, reply)
            frame = self._ws.call("step", action)
        except Forfeit as exc:
            self.forfeit = exc
            self.done = True
            return self.observation, 0.0, True
        reward = float(frame.get("reward") or 0.0)
        # THE EPISODE RETURN, AND THE ONLY ARITHMETIC IN THIS FILE. A framework
        # that reads one number off a finished episode reads the LAST reward by
        # default. Wordle pays per guess and dyna grades three queries, so the
        # last one is a fraction of what the episode was worth.
        self.total += reward
        self.steps += 1
        self.done = bool(frame.get("done"))
        self.observation = frame["observation"]
        return self.observation, reward, self.done

    def close(self):
        """Release the socket. Idempotent, because `cleanup` runs after `step`."""
        if self._ws is not None:
            self._ws.close()
            self._ws = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
        return False
