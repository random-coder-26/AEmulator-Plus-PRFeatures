# Added for AEmulator Plus, 2026-12-25. GPL-3.0. Ubuntu Touch only.
# ubuntu-app-launch asks cgmanager which processes a job has: Unity8 matches an app's connection to the app it started by it, and segfaults
# when there is no cgmanager. There are no cgroups for an app to manage, so this answers the one question from the files the app jobs write
# (their own pid, which exec keeps). Peer to peer D-Bus, as cgmanager's own socket; evdevid.so sends the connection here.
from gi.repository import Gio, GLib

XML = """<node><interface name="org.linuxcontainers.cgmanager0_0">
<method name="GetTasks"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="ai" direction="out"/></method>
<method name="GetTasksRecursive"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="ai" direction="out"/></method>
<method name="Ping"><arg type="i" direction="in"/></method>
</interface></node>"""
node = Gio.DBusNodeInfo.new_for_xml(XML)
keep = []

def call(conn, sender, path, iface, method, args, invocation):
    if method == "Ping":
        invocation.return_value(None)
        return
    name = args.unpack()[1].rsplit("/", 1)[-1]          # "upstart/application-legacy-<app>-<instance>"
    pids = []
    try:
        with open("/tmp/aemu-cg/" + name) as f:
            pids = [int(x) for x in f.read().split()]
    except (IOError, ValueError):
        pass
    print("cgstub:", method, name, pids, flush=True)
    invocation.return_value(GLib.Variant("(ai)", (pids,)))

def connected(server, conn):
    conn.register_object("/org/linuxcontainers/cgmanager", node.interfaces[0], call, None, None)
    keep.append(conn)
    return True

try:
    import os
    os.unlink("/tmp/aemu-cgm")
except OSError:
    pass
server = Gio.DBusServer.new_sync("unix:path=/tmp/aemu-cgm", Gio.DBusServerFlags.AUTHENTICATION_ALLOW_ANONYMOUS, Gio.dbus_generate_guid(), None, None)
server.connect("new-connection", connected)
server.start()
print("cgstub: listening", flush=True)
GLib.MainLoop().run()
