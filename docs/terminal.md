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
