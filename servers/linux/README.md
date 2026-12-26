# Vein for Linux desktops

`wayland.c` serves Hyprland, Sway and alike; `portal.c` serves GNOME and KDE Plasma.

`./build.sh codec` and `./build.sh linux` make `build/vein-server` for Linux. It runs as you, inside your session.

- **Hyprland, Sway and alike:** nothing to allow.
- **GNOME and KDE Plasma:** the desktop asks once whether Vein may share the screen. Leave "remember" ticked, or it asks at every start. GNOME also has a switch, "Allow Remote Interaction", that is off at first: without it you can only watch.
- **Locked screens:** KDE can be unlocked from a client. GNOME ends every remote session when it locks and allows none until someone unlocks it at the desk. Vein keeps the screen from locking by itself while you are connected, and comes back after an unlock. For use without anyone there, turn off GNOME's automatic lock.

```sh
build/vein-server install    # starts with your desktop; takes the options that `--help` lists
build/vein-server key        # the key for your client
```

It listens on UDP 4900 on every address unless you give `--listen`.
