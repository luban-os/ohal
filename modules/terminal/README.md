# openhal.terminal

Programs on terminals that are left and joined again: the program goes on whether anyone looks or not, and whoever comes
later is given the screen as it stands.

```bash
openhal-terminal --bus <router> --as term/1 --size 80x24 -- bash    # offers the terminal on openbus
openhal-terminal --check                                            # whether a terminal can be made here
```

| Module | What it holds |
|---|---|
| `openhal.terminal.pty` | `make_provider()`: terminals in this process, by openhal's interface |
| `openhal.terminal.pty.kept` | what is kept for who comes later: the last output, and the modes that hold |
| `openhal.terminal.pty.serve` | one terminal offered on openbus; what `openhal-terminal` is |
| `openhal.terminal.pty.session` | one program on a terminal, as a system gives it |
| `openhal.terminal.pty.bus` | looking at a terminal another program provides on openbus: started here, or joined at its path |
| `src/native/` | pseudo-terminals on Linux and macOS, the pseudo console on Windows, `openhal-terminal` over openbus in an ok image, and none |

- It draws no screen and reads no keys: whoever looks does.
- On Windows the console host redraws, so what is seen is its drawing of the program's output.
- A viewer that falls 8 MiB behind is let go, and may join again.

`mcpp test -p terminal` runs its cases. More: [terminals](../../docs/terminal.md).
