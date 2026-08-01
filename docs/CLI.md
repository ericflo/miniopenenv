# The OpenEnv CLI

`openenv` is the human door into an OpenEnv environment. It opens interactive
sessions, describes discovery documents, executes scripted steps, and diagnoses
the client path. Protocol explanation is an optional layer on each operation.

It is written in C99 and uses the public miniopenenv client API. It has no list
of known environments. The interface is rebuilt for every connection from
`GET /metadata`, `GET /schema`, and the observations the server returns. That
means it works with this repository's games and math tasks, the upstream Python
server, and third-party OpenEnv servers that publish the same protocol.

## Install the command

Install only the CLI into a user prefix already on `PATH`:

```console
$ make install-cli PREFIX=$HOME/.local
install-cli: /home/you/.local/bin/openenv
$ openenv --version
openenv 0.1.0
```

The full `make install` also installs the library, headers, example servers,
and diagnostics. It is not required just to get the command.

## Start with a URL

```console
$ openenv connect http://127.0.0.1:8000
```

The URL is the entire selection mechanism. There is no environment registry,
game launcher, or per-environment command. The CLI asks that server for
`/metadata` and `/schema`, opens `/ws`, and builds the interaction from what it
receives.

Against a server on another port or machine:

```console
$ openenv connect http://127.0.0.1:8803
```

The subcommand is optional because connecting is the natural default:

```console
$ openenv :8803
```

`:8803` is a loopback shorthand for `http://127.0.0.1:8803`. With no URL, the
CLI uses OpenEnv's usual local port, `http://127.0.0.1:8000`.

The first screen tells you what the selected server published and what an action
looks like. Then it resets an episode. If the observation has an `input_text`
string, that becomes the main view. Otherwise the complete observation is
shown as readable JSON.

For example, if the URL happens to serve a grid game whose integer schema says
`0 left, 1 straight, 2 right`, the generic control inference makes arrow keys
and WASD useful. A text-answer environment at the same URL gets a line prompt
instead. Neither name appears in the CLI.

## How the controls stay generic

The CLI chooses the smallest honest input surface the schema permits:

1. One string field gets a text prompt. This feels natural for Wordle and the
   math environments.
2. One number or boolean field accepts a bare value. The CLI wraps it in the
   action object named by the schema.
3. An integer description such as `0 up, 1 right, 2 down, 3 left` also gets
   direct arrow and WASD controls. The words and values come from the schema;
   the CLI does not know which game it is controlling. Digits remain available
   for exact input.
4. Several fields get `:form`, a guided editor generated from their types,
   descriptions, defaults, required list, and enum choices.
5. Exact JSON is always available. No convenience is allowed to hide the real
   action or make an unannounced guess.

This last point matters for unusual schemas. Enter an object directly, or use
`:json {"field": value}`. For a single field whose value itself begins with a
colon, use `:value VALUE`.

## Useful commands in a session

Type `:help` for the current list. The commands worth remembering are:

| Command | What it does |
|---|---|
| `:form` | opens the schema-generated action editor |
| `:json { ... }` | sends one exact action object |
| `:reset [{ ... }]` | starts another episode, optionally with reset data |
| `:state` | asks for the WebSocket state snapshot |
| `:schema` / `:metadata` | revisits the server's discovery documents |
| `:view auto\|text\|json\|both` | changes only the presentation |
| `:trace off\|on\|teach` | changes the explanation layer without reconnecting |
| `:quit` | closes the session cleanly |

On an integer action in a real terminal, Enter opens the same line/command
prompt; `r`, `t`, `?`, and `q` reset, toggle tracing, show help, and quit.

The CLI redraws a terminal by default so boards remain boards instead of long
scrolls. `--scroll` preserves every observation, which is useful for logs and
screen readers. `--view both` puts the friendly text and exact observation next
to one another.

## Learn the protocol at the pace you want

`-v` prints the logical messages around the experience:

```console
$ openenv :8803 -v
  -> WS  {"type":"step","data":{"turn":1}}
  <- WS  {"type":"observation","data":{"observation":{...},"reward":0.01,"done":false,"metadata":{}}}
```

`-vv` adds a short explanation the first time a rule appears: discovery is
HTTP and stateless; the WebSocket is lock-step and has no request IDs; reward
and done live beside the observation; `done` is the only terminal signal; and
close is answered by silence. The notes appear once, not after every step.

These are decoded protocol messages, not a packet capture. To see HTTP lines,
WebSocket frame bits, masking keys, and literal peer bytes, use
`openenv-probe`. The two programs have different jobs: the CLI makes an
environment pleasant to use; the probe makes the transport impossible to hide.

## Describe, execute, and diagnose

`describe` is a quick orientation before writing an agent:

```console
$ openenv describe http://127.0.0.1:8803
$ openenv describe http://127.0.0.1:8803 --json > discovery.json
```

The first form summarizes the human description and action fields. `--json`
emits one machine-readable object containing the exact metadata and schema.

`exec` resets once and sends step data in order. A single-field action may use
the same shorthand as `connect`; an arbitrary action is exact JSON.

```console
$ openenv exec :8803 --reset '{"seed":7}' \
      --step 0 --step 1 --step 2 --repeat 10 --max-steps 30 -v
```

It stops immediately on `done`. A maximum is still useful because OpenEnv does
not require episodes to end. Exit code 2 means the command or action could not
be formed; exit code 1 means the environment or connection failed.

`doctor` exercises the generic client path without inventing an action: URL
validation, health, WebSocket connection, metadata, schema, reset, and state.

```console
$ openenv doctor :8803
  ok  URL          accepted by the plaintext client
  ok  health       GET /health became ready
  ok  WebSocket    WS /ws connected
  ...

All generic client checks passed. No step was guessed or sent.
```

## Deliberate boundaries

- Peer text is treated as untrusted. Control bytes, including terminal escape
  sequences, are escaped before display. Color and screen clearing are emitted
  only by the CLI; `NO_COLOR` and `--no-color` disable color.
- Input, discovery, and printing have named hard limits. Oversized data fails
  with a direct message rather than being truncated into a different action.
- While a person thinks, the CLI services WebSocket heartbeats every fifteen
  seconds. A slow answer does not quietly turn into a dead session.
- This executable uses POSIX terminal controls for direct keys. Line mode and
  the protocol logic are still C99, and `--line` is the explicit fallback.
- miniopenenv deliberately links no TLS library. Use a local plaintext reverse
  proxy for an HTTPS/WSS environment; the CLI will not silently downgrade it.

The source is [`../examples/openenv_cli.c`](../examples/openenv_cli.c). Its
built-in parser and control checks run during `make check`; `--self-test` runs
them directly.
