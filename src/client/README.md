# src/client/ — driving the protocol from the other end

```sh
grep -c . src/client/client.c              # the whole client, comments included
grep -rn 'oe_ws_\|oe_net_' src/proto/      # -> nothing. The protocol dials nothing.
./build/rel/tests/t_client                 # 213 checks; two of them open a socket
```

Two files, and one of them is a header describing a struct with five members.
That is the entire client, and it is small for the same reason the server is
small: **every byte it sends and every rule it applies to what comes back lives
in `src/proto/client_codec.c`**, which makes no system call and is tested with
no port open.

## The split, and where each half is tested

| Half | Where | What it decides | How it is tested |
|------|-------|-----------------|------------------|
| the protocol | `src/proto/client_codec.c` | the five messages a client may send, the four it may receive, which fields come from the top level, and the URL a base URL derives to | `tests/t_client.c` parts 1–5, and every recorded server frame in the corpus, with no socket |
| the host | `src/client/client.c` | when to read, how long to wait, what a closed socket means, and how large a buffer to grow | `tests/t_client.c` part 6, which forks our own server and drives a real episode |

`client.h` is the seam between them: it holds `oe_dial`, which is what is left
of a URL once the protocol has finished with it — a host for the resolver, a
port, the authority for the `Host` header, and the request target. Splitting it
out is what lets the table of URLs a client will and will not dial be a test
rather than a paragraph.

## The shape of the whole thing

```
    one request frame  ->  block  ->  exactly one response frame
```

There is no pipelining, no correlation id, no session id and no
server-initiated message, so there is no state machine, no queue and no
callback. Every entry point is that line with a different `type` in it. The
protocol's own words for this are MUSTs 8.B.7 and 8.B.16 in
[`docs/PROTOCOL.md`](../../docs/PROTOCOL.md#the-twenty-client-requirements),
which is where all twenty client requirements are published — the ones cited by
number from this directory, from `src/proto/client_codec.c` and from the
installed header.

## Three rules a plausible client gets wrong

Each of these has a case in `tests/t_client.c` named after it, and each is a
place where being reasonable is being wrong:

1. **`reward` and `done` come off the TOP LEVEL of `data`** (MUST 8.B.12). The
   copies inside `observation` are the model's class defaults and always read
   `null` and `false`, so a client that reads them there runs episodes that
   never end. Two shipped upstream environments do exactly that.
2. **`reward` is `null`, `true`, `false`, an integer or a float** (MUST 8.B.13).
   A `double` field silently turns `true` into a number nobody sent, and this
   transport coerces nothing — the coercion is the HTTP encoder's, and that is
   the other transport.
3. **Unknown keys inside `observation` are normal** (MUST 8.B.15). An
   observation is whatever the environment declared; a client that refused a key
   it had not heard of would work against exactly one environment.

## The one number that is not the server's

`OE_WS_MAX_FRAME_CLIENT` is sixty-four times `OE_WS_MAX_FRAME`, and the
asymmetry is deliberate: **a server chooses what it will accept, a client must
accept what the peer sends.** A server is dialled by strangers, sixty-four at a
time, and its per-frame cap is a memory budget multiplied by that number; a
client dialled out to one address its operator chose and holds one peer, and
what that peer sends is an observation, which can be megabytes. `wire/limits.h`
carries the argument beside both constants, `wire/ws.c` rule 7 is the single
branch that picks between them, and
`one_frame_two_caps_and_the_reader_decides_which` in `tests/t_client.c` is the
case that pins it.

## Marker polarity

**Everything in this directory is our own hosting decision unless a marker says
it is not** — the same polarity as `src/server/`, and the opposite of
`src/proto/`.

| Marker | Means |
|---|---|
| `WART-##:` | the reference does this odd thing and we reproduce it — four lines: claim / reference / observed / honoured-by |
| `GAP-##:` | nobody specified this and we chose — three lines: unspecified / we chose / a different implementer might |
| `CONF-##:` | this line satisfies a numbered conformance MUST — one line |
| `SAFETY:` | this check exists because the input is hostile — one line |
| `POLICY:` | this is our free choice and yours to change |

`make docs` turns them into [`docs/WARTS.md`](../../docs/WARTS.md),
[`docs/GAPS.md`](../../docs/GAPS.md) and
[`docs/BOUNDARY.md`](../../docs/BOUNDARY.md), and `make check` fails when any of
the three goes stale.

## Two honest limits, stated here rather than discovered

- **No TLS.** `wss://` is refused at `oe_client_open` with a sentence naming the
  problem, not attempted and failed. The reference's own HF Spaces provider
  answers this by running a local plaintext proxy and pointing the client at it
  (`hf_sandbox_provider.py:286-292`), which is the same answer.
- **No background pong.** The pong this client owes a server's ping is written
  when you next call, not by a thread you did not ask for. The reference server
  pings at 20 s and closes at 40 s (uvicorn's stock `ws_ping_interval` and
  `ws_ping_timeout`; measured — a step at 30 s idle is `OE_OK`, the same step at
  42 s is `OE_EOF` with *keepalive ping timeout*). Since OpenEnv has no session
  id, a reconnect is a **new environment instance**, so the rollout is lost
  rather than delayed.

  `oe_client_pump(c, 0)` is the answer where a thread would have been: it reads
  whatever control frames have arrived, writes the pongs they oblige, and
  returns. Put it in your think loop. It is the one call on a handle that does
  **not** obey the memory rule — the previous result is still live afterwards,
  because a keepalive that invalidated the observation you are reasoning about
  would be unusable in the loop it exists for.
