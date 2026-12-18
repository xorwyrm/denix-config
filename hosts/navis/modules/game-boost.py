"""Connect Plasma game windows to Feral GameMode for this session."""

import os
from pathlib import Path
import signal
import sys

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib, GLibUnix

NAME = "local.navis.GameBoost"
KWIN = "org.kde.KWin"
MODE = "com.feralinteractive.GameMode"
NOTIFICATIONS = "org.freedesktop.Notifications"
POWER = "org.freedesktop.UPower.PowerProfiles"
EFFECTS = {
    "glass", "kwin4_effect_shapecorners", "squash", "scale", "maximize",
    "fullscreen", "fade", "fadingpopups", "slidingpopups", "slidingnotifications",
    "slide", "windowaperture", "startupfeedback",
}
STATE = Path(os.environ["RUNTIME_DIRECTORY"]) / "unloaded"


def game_window(pid, identity):
    names = set(identity.split())
    if names & {"steam", "steamwebhelper", "epicgameslauncher", "epicgameslauncher.exe",
                "heroic", "lutris", "org.prismlauncher.prismlauncher", "minecraft-launcher"}:
        return False
    if any(name.startswith("steam_app_") for name in names) or names & {
        "steam_proton", "fortniteclient-win64-shipping.exe", "com.mojang.minecraft",
        "minecraft", "mcpelauncher-client",
    }:
        return True
    try:
        process = Path("/proc") / str(pid)
        if b"/app-steam-app" in (process / "cgroup").read_bytes():
            return True
        data = (process / "environ").read_bytes()
    except OSError:
        return False
    # Only inspect launcher markers for the process owning a new normal window.
    for entry in data.split(b"\0"):
        key, _, value = entry.partition(b"=")
        if key in (b"SteamAppId", b"SteamGameId") and value.isdigit() and value.strip(b"0"):
            return True
        if key in (b"HeroicAppName", b"HEROIC_APP_NAME", b"LUTRIS_GAME_UUID", b"LUTRIS_GAME_NAME") and value:
            return True
        if key == b"GAMEID" and value.startswith(b"umu-"):
            return True
        if key == b"STORE" and value == b"egs":
            return True
    return False


def interface(bus, name, path, api):
    return dbus.Interface(bus.get_object(name, path, introspect=False, follow_name_owner_changes=True), api)


def attempt(method, *args):
    try:
        return method(*args, timeout=4)
    except dbus.DBusException as error:
        print(error, file=sys.stderr)


class Boost(dbus.service.Object):
    def __init__(self, bus):
        self.bus = bus
        self.windows = {}
        self.registered = set()
        self.pending = None
        self.active = False
        self.quiet = self.performance = self.notifications = None
        self.kwin = None
        self.power = interface(dbus.SystemBus(), POWER, "/org/freedesktop/UPower/PowerProfiles", POWER)
        self.mode = interface(bus, MODE, "/com/feralinteractive/GameMode", MODE)
        super().__init__(dbus.service.BusName(NAME, bus, do_not_queue=True), "/GameBoost")
        for event in ("GameRegistered", "GameUnregistered"):
            bus.add_signal_receiver(self.schedule, event, MODE, bus_name=MODE)
        bus.watch_name_owner(KWIN, self.attach)
        bus.watch_name_owner(MODE, self.mode_changed)
        bus.watch_name_owner(NOTIFICATIONS, self.notifications_changed)

    def attach(self, owner):
        self.kwin = owner
        self.windows.clear()
        if not owner:
            self.schedule()
            return
        self.scripting = interface(self.bus, owner, "/Scripting", "org.kde.kwin.Scripting")
        self.effects = interface(self.bus, owner, "/Effects", "org.kde.kwin.Effects")
        if self.scripting.isScriptLoaded(NAME):
            self.scripting.unloadScript(NAME)
        number = self.scripting.loadScript(sys.argv[1], NAME)
        if number < 0:
            raise RuntimeError("Could not load the Game Boost window listener")
        script = interface(self.bus, owner, f"/Scripting/Script{number}", "org.kde.kwin.Script")
        script.run()

    @dbus.service.method(NAME, in_signature="sss", out_signature="", sender_keyword="sender")
    def Window(self, key, pid, identity, sender=None):
        if sender != self.kwin:
            return
        pid = int(pid)
        if pid > 0 and game_window(pid, identity):
            self.windows[key] = pid
        elif self.windows.pop(key, None) is None:
            return
        self.schedule()

    @dbus.service.method(NAME, in_signature="", out_signature="", sender_keyword="sender")
    def Ready(self, sender=None):
        if sender == self.kwin:
            print("Watching Plasma game windows")
            self.schedule()

    def mode_changed(self, owner):
        self.registered.clear()
        self.schedule()

    def notifications_changed(self, owner):
        self.quiet = None
        self.notifications = interface(self.bus, owner, "/org/freedesktop/Notifications",
                                       NOTIFICATIONS) if owner else None
        if self.active:
            self.inhibit()

    def inhibit(self):
        if self.notifications and self.quiet is None:
            self.quiet = attempt(self.notifications.Inhibit, "Game Boost", "Game running",
                                 dbus.Dictionary({}, signature="sv"))

    def schedule(self, *_):
        # Coalesce the burst of subprocesses and splash windows at launch.
        if self.pending is None:
            self.pending = GLib.timeout_add(350, self.update)

    def update(self):
        self.pending = None
        wanted = set(self.windows.values())
        clients = attempt(self.mode.ListGames)
        if clients is None:
            self.pending = GLib.timeout_add_seconds(3, self.update)
            return
        current = {pid for pid, _ in clients}
        self.registered.intersection_update(current)
        # The native GameMode API takes the requester before the game PID.
        for pid in self.registered - wanted:
            if attempt(self.mode.UnregisterGameByPID, os.getpid(), pid) == 0:
                self.registered.remove(pid)
                current.discard(pid)
        for pid in wanted - current:
            if attempt(self.mode.RegisterGameByPID, os.getpid(), pid) == 0:
                self.registered.add(pid)
        self.set_active(bool(wanted or current))

    def set_active(self, active):
        if active != self.active:
            self.active = active
            print("Game Boost on" if active else "Game Boost off")
            if active:
                self.inhibit()
                self.performance = attempt(self.power.HoldProfile, "performance", "Game running", NAME)
            else:
                if self.quiet is not None:
                    attempt(self.notifications.UnInhibit, self.quiet)
                    self.quiet = None
                if self.performance is not None:
                    attempt(self.power.ReleaseProfile, self.performance)
                    self.performance = None

        if not self.kwin:
            return
        # Remember exactly which effects we own, even across a service restart.
        # Never edit kwinrc or toggle effects that were already off.
        saved = STATE.read_text().splitlines() if STATE.exists() else []
        if active:
            loaded = dbus.Interface(self.effects, dbus.PROPERTIES_IFACE)
            names = attempt(loaded.Get, "org.kde.kwin.Effects", "loadedEffects")
            suspend = [name for name in names or [] if name in EFFECTS]
            if suspend:
                STATE.write_text("\n".join(dict.fromkeys(saved + suspend)))
                for name in suspend:
                    attempt(self.effects.unloadEffect, name)
        elif saved:
            for name in saved:
                if not attempt(self.effects.isEffectLoaded, name):
                    if not attempt(self.effects.loadEffect, name):
                        print(f"Could not restore {name}", file=sys.stderr)
            STATE.unlink(missing_ok=True)

    def stop(self):
        if self.kwin:
            attempt(self.scripting.unloadScript, NAME)
        for pid in self.registered:
            attempt(self.mode.UnregisterGameByPID, os.getpid(), pid)
        self.set_active(False)


DBusGMainLoop(set_as_default=True)
loop = GLib.MainLoop()
boost = Boost(dbus.SessionBus())
GLibUnix.signal_add(GLib.PRIORITY_DEFAULT, signal.SIGTERM, loop.quit)
try:
    loop.run()
finally:
    boost.stop()
