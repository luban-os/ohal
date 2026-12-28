"""A person before a mutter without a screen (`mutter --headless`): goes over it with the pointer and presses its middle button,
until it is ended. Wayland gives the clipboard only to a program that somebody has pressed a button or a key for. The left one would
move a window by its title, or make it as large as the screen, while a case asks for its size."""
import sys
import time

from gi.repository import Gio, GLib

REMOTE = "org.gnome.Mutter.RemoteDesktop"
MIDDLE = 0x112
WIDTH, HEIGHT = 1280, 720
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)


def call(path, interface, method, form=None, *of):
    return bus.call_sync(REMOTE, path, interface, method, GLib.Variant(form, of) if form else None, None, Gio.DBusCallFlags.NONE, 5000, None)


why = None
for _ in range(100):
    try:
        (session,) = call("/org/gnome/Mutter/RemoteDesktop", REMOTE, "CreateSession").unpack()
        break
    except GLib.Error as error:
        why = error
        time.sleep(0.1)
else:
    sys.exit(f"no compositor to press at: {why}")
call(session, f"{REMOTE}.Session", "Start")


def move(x, y):
    call(session, f"{REMOTE}.Session", "NotifyPointerMotionRelative", "(dd)", float(x), float(y))


while True:
    for y in range(20, HEIGHT, 40):
        move(-2 * WIDTH, -2 * HEIGHT), move(0, y)
        for _ in range(40, WIDTH, 80):
            move(80, 0)
            for down in (True, False):
                call(session, f"{REMOTE}.Session", "NotifyPointerButton", "(ib)", MIDDLE, down)
            time.sleep(0.002)
