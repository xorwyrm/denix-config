// Track windows across focus changes, minimization, and virtual desktops.
// Keep titles and command lines out of the session bus.
function report(window, closed) {
    const identity = closed ? "" : [window.resourceClass, window.resourceName,
        window.desktopFileName].join(" ").toLowerCase();
    callDBus("local.navis.GameBoost", "/GameBoost", "local.navis.GameBoost",
        "Window", String(window.internalId), closed ? "0" : String(window.pid), identity);
}

function watchWindow(window) {
    if (!window.normalWindow) return;
    window.windowClassChanged.connect(() => report(window, false));
    window.desktopFileNameChanged.connect(() => report(window, false));
    report(window, false);
}

workspace.windowAdded.connect(watchWindow);
workspace.windowRemoved.connect(window => {
    if (window.normalWindow) report(window, true);
});
workspace.windowList().forEach(watchWindow);
callDBus("local.navis.GameBoost", "/GameBoost", "local.navis.GameBoost", "Ready");
