# A program on a terminal (`openhal-terminal`)

```
openhal-terminal --bus <router> --as <path> --size <cols>x<rows> [--cwd <directory>] -- <program> [arguments]
openhal-terminal --check
```

It says `ready` once the terminal is offered at `<path>` (the bytes) and `<path>/control` (`describe`,
`resize`, `close`; the end as an event) and the program runs, and ends with the program's status
(openhal §10.7). Before `ready` its status is its own: 2 arguments, 69 no terminal here, 73 path refused,
75 no router, 127 the program cannot be started. On Windows the console host draws the program's screen and
that drawing is what is written; the console is in UTF-8, and an end by Ctrl-C is told as signal 2, by
`close` as signal 1.

## Looked at from a program

`openhal.terminal.pty.bus` is the other side: it starts `openhal-terminal` on a router, or joins a terminal at its path, and
gives the same session a system's own pseudo-terminal does. `router` is where the router's stream socket is: the router
listens on `unix:<router>`, which an ok image's router and a system's program both reach (an image's `local:` names are
message sockets). A terminal that is left goes on and is given what was kept when it is joined again, also after the router
was started anew under the same name.

In an ok image there is no pseudo-terminal of the system's to make: `openhal.terminal.pty.given` names the maker and the
router, and `run` is then `openhal-terminal`'s, its program bound to this process as a program on a terminal of its own is.
