#!/bin/sh
# Added for AEmulator Plus, 2026-12-28. GPL-3.0.
# Stands in for systemd on a Tizen 5.x guest (a Wayland system: Enlightenment is the compositor, there is no X server). The app starts
# this as the VM's one service. Order: the D-Bus buses, vconf's storage daemon, the security services the platform asks about, the
# compositor with the display libraries of the engine (see native/tizen5), the application manager, then the home screen.
export PATH=/bin:/usr/bin:/sbin:/usr/sbin
. /etc/profile >/dev/null 2>&1
export PATH=/bin:/usr/bin:/sbin:/usr/sbin
export HOME=/opt/usr/home/owner LANG=en_US.UTF-8 XDG_RUNTIME_DIR=/run
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/aemu-system-bus DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/aemu-session-bus
# the engine library: the display backend in the compositor, and everywhere the capture of what Tizen sends to dlog (its daemon is not here)
export LD_PRELOAD=/opt/aemu/libaemu_tizen5.so AEMU_TRACE=1
export WAYLAND_DISPLAY=wayland-0 ELM_ENGINE=wayland_shm ECORE_EVAS_ENGINE=wayland_shm ELM_ACCEL=none ELM_PROFILE=wearable

rm -rf /run/aul/daemons/.amd-sock /run/wayland-0* /run/.wm_ready /run/tdm-socket* /tmp/.launchpad* /tmp/alaunch /tmp/amd_ready /tmp/aemu-system-bus /tmp/aemu-session-bus
mkdir -p /run/dbus /run/lock /run/cynara /tmp
chmod 700 /run 2>/dev/null
echo "console=tty0 root=/dev/mmcblk0p13 rootwait rw" > /opt/aemu/cmdline
rm -f /tmp/*.out

# the runtime directories systemd-tmpfiles makes at boot (/run/aul and many more): plain directory lines only
for f in /usr/lib/tmpfiles.d/*.conf /etc/tmpfiles.d/*.conf; do
    [ -f "$f" ] || continue
    while read -r type path mode rest; do
        case "$type" in d|D) ;; *) continue ;; esac
        case "$path" in /run/*|/var/run/*|/tmp/*|/var/tmp/*) ;; *) continue ;; esac
        mkdir -p "$path" 2>/dev/null
        case "$mode" in [0-7][0-7][0-7]|[0-7][0-7][0-7][0-7]) chmod "$mode" "$path" 2>/dev/null ;; esac
    done < "$f"
done

# per-user socket directories of the application framework (amd makes them at login on a device)
for u in $(id -u) 5001; do mkdir -p /run/aul/daemons/$u /run/aul/apps/$u; chmod 700 /run/aul/daemons/$u /run/aul/apps/$u 2>/dev/null; done

# the guest's own logs are not part of the app's log archive: what matters in them is printed here, into the session log
show() {
    for f in "$@"; do
        [ -s "$f" ] || continue
        echo "----- $f"
        tail -n 40 "$f"
    done
}
# a service that is not there, or ends at once, is reported; the session goes on without it. start NAME PROGRAM COMMAND [ARGS]
start() {
    name=$1; prog=$2; shift 2
    [ -x "$prog" ] || { echo "aemu: $name: $prog is missing"; return 1; }
    "$@" > /tmp/$name.out 2>&1 &
    echo $! > /tmp/$name.pid
}

for t in system session; do /usr/bin/dbus-daemon --config-file=/etc/aemu-$t-bus.conf --fork --nopidfile > /tmp/dbus-$t.out 2>&1; done
ln -sf /tmp/aemu-system-bus /run/dbus/system_bus_socket

# vconf in Tizen 5 keeps its keys in buxton2; the platform services ask cynara and security-manager before they answer anything
# (its policy checks go through cynara asynchronously and never match their answers here: it is told to allow, as a device in development mode)
start buxton2 /usr/sbin/buxton2d /usr/bin/env BUXTON_CYNARA_PERMISSIVE_MODE=1 /usr/sbin/buxton2d -f
sleep 3
# (both end at once unless their sockets are handed to them, which systemd does: aemu-activate does it here)
ACT=/opt/aemu/aemu-activate
start cynara /usr/bin/cynara $ACT 0777:/run/cynara/cynara.socket 0700:/run/cynara/cynara-admin.socket 0060:/run/cynara/cynara-agent.socket \
    0060:/run/cynara/cynara-monitor-get.socket -- /usr/bin/cynara
# its policy loader runs first (systemd orders it before the socket); the SMACK part of it fails here, the flag file it leaves is what counts
[ -x /usr/bin/security-manager-rules-loader ] && /usr/bin/security-manager-rules-loader > /tmp/security-rules.out 2>&1
start security-manager /usr/bin/security-manager $ACT 0777:/run/security-manager.socket -- /usr/bin/security-manager
sleep 3

# the compositor: its own settings file, the display libraries of the engine (Tizen's TDM and TBM backends need the SoC)
set -a
. /etc/sysconfig/enlightenment
set +a
export EINA_LOG_DLOG_ENABLE=0 E_LOG_DLOG_ENABLE=0 ECORE_EVAS_FORCE_SYNC_RENDER=1
# TDM: the backend without a device; TBM: shared-memory buffers (libtbm_default.so is made a link to the engine's backend)
/usr/bin/enlightenment > /tmp/e.out 2>&1 &
EPID=$!
n=0
while [ ! -e /run/.wm_ready ] && [ $n -lt 90 ] && kill -0 $EPID 2>/dev/null; do sleep 1; n=$((n+1)); done
if ! kill -0 $EPID 2>/dev/null; then
    echo "aemu: the compositor did not start"
    show /tmp/e.out /tmp/buxton2.out /tmp/cynara.out /tmp/security-manager.out
    exit 1
fi
echo "aemu: compositor ready after ${n}s"

export AUL_PID=$$
# (launchpad renames itself over its first argument, hence the room)
/usr/bin/launchpad-process-pool "                                                                                                                                  " > /tmp/launchpad.out 2>&1 &
sleep 3
# amd of Tizen 5 signals nothing but its socket; if it ends (it does when something it needs is not up yet) it is started again
tries=0
while [ $tries -lt 4 ]; do
    tries=$((tries+1))
    rm -f /run/aul/daemons/.amd-sock
    /usr/bin/amd > /tmp/amd.out 2>&1 &
    APID=$!
    n=0
    while [ ! -S /run/aul/daemons/.amd-sock ] && [ $n -lt 60 ] && kill -0 $APID 2>/dev/null; do sleep 1; n=$((n+1)); done
    [ -S /run/aul/daemons/.amd-sock ] && kill -0 $APID 2>/dev/null && break
    echo "aemu: amd attempt $tries did not come up"
    show /tmp/amd.out /tmp/launchpad.out
    kill $APID 2>/dev/null
    sleep 3
done
sleep 3
# launch_app gives up on the answer before a slow first start is over; the app comes up all the same
/usr/bin/launch_app com.samsung.w-home > /tmp/homescreen.out 2>&1
echo "aemu: Tizen session started"
(sleep 45; show /tmp/e.out /tmp/amd.out /tmp/launchpad.out /tmp/homescreen.out /tmp/buxton2.out /tmp/cynara.out /tmp/security-manager.out
 echo "----- processes"; ps ax | cut -c1-150) &
wait $EPID
echo "aemu: the compositor ended"
show /tmp/e.out
