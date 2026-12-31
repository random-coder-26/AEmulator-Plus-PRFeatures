#!/bin/sh
# Added for AEmulator Plus, 2026-12-26. GPL-3.0.
# Stands in for systemd on a Tizen 2.4 guest: X with the engine's drivers, the D-Bus buses, Enlightenment, Tizen's application
# manager, then the home screen. The app starts this as the VM's one service; everything else is a child of it.
export PATH=/bin:/usr/bin:/sbin:/usr/sbin
. /etc/profile >/dev/null 2>&1
export PATH=/bin:/usr/bin:/sbin:/usr/sbin
export DISPLAY=:0 HOME=/opt/home/app XDG_RUNTIME_DIR=/tmp LANG=en_US.UTF-8
export LD_LIBRARY_PATH=/opt/aemu/gl
export ELM_ENGINE=software_x11 ECORE_EVAS_ENGINE=software_x11 ELM_ACCEL=none
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/aemu-system-bus DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/aemu-session-bus

# sockets and flags of the last run would pass for this run's
rm -rf /tmp/.X0-lock /tmp/.X11-unix /tmp/.launchpad* /tmp/alaunch /tmp/amd_ready /tmp/.wm_ready /tmp/aemu-system-bus /tmp/aemu-session-bus /var/run/memory
echo "console=tty0 root=/dev/mmcblk0p13 rootwait rw" > /opt/aemu/cmdline
mkdir -p /tmp/.X11-unix /var/run/dbus /var/xkb /run/dbus
rm -f /tmp/.tX0-lock /tmp/Xorg.log /tmp/*.out

# The guest's own logs are not part of the app's log archive: what matters in them is printed here, into the session log
show() {
    for f in "$@"; do
        [ -s "$f" ] || continue
        echo "----- $f"
        tail -n 40 "$f"
    done
}

/usr/bin/Xorg :0 -config xorg.aemu.conf -configdir /etc/X11/aemu.conf.d -sharevts -novtswitch -noreset -nolisten tcp -ac -logfile /tmp/Xorg.log > /tmp/x.out 2>&1 &
XPID=$!
n=0
while [ ! -e /tmp/.X11-unix/X0 ] && [ $n -lt 60 ] && kill -0 $XPID 2>/dev/null; do sleep 1; n=$((n+1)); done
sleep 5
if ! kill -0 $XPID 2>/dev/null; then
    echo "aemu: the X server did not start"
    show /tmp/x.out /tmp/Xorg.log
    exit 1
fi
for t in system session; do /usr/bin/dbus-daemon --config-file=/etc/aemu-$t-bus.conf --fork --nopidfile > /tmp/dbus-$t.out 2>&1; done
ln -sf /tmp/aemu-system-bus /run/dbus/system_bus_socket

# vconf: the memory-backed settings, which Tizen fills at every boot
/bin/sh /etc/rc.d/init.d/vconf-init > /tmp/vconf.out 2>&1
chmod -R a+rwX /var/run/memory /opt/var/kdb/db /opt/var/kdb/file
/usr/bin/vconftool set -t int memory/pm/state 1 -f
for k in language regionformat; do /usr/bin/vconftool set -t string db/menu_widget/$k en_US.UTF-8 -f; done

/usr/bin/enlightenment_start -profile tizen -i-really-know-what-i-am-doing-and-accept-full-responsibility-for-it > /tmp/e.out 2>&1 &
sleep 15
export AUL_PID=$$
# (launchpad renames itself over its first argument, hence the room)
/usr/bin/launchpad-process-pool "                                                                                                                                  " > /tmp/launchpad.out 2>&1 &
sleep 3
# amd asserts when something it needs is not up yet: its output goes into the log at once, and it is started again
tries=0
while [ ! -e /tmp/amd_ready ] && [ $tries -lt 4 ]; do
    tries=$((tries+1))
    /usr/bin/amd > /tmp/amd.out 2>&1 &
    APID=$!
    n=0
    while [ ! -e /tmp/amd_ready ] && [ $n -lt 90 ] && kill -0 $APID 2>/dev/null; do sleep 1; n=$((n+1)); done
    if [ ! -e /tmp/amd_ready ]; then
        echo "aemu: amd attempt $tries did not come up"
        show /tmp/amd.out /tmp/launchpad.out /tmp/e.out
        kill $APID 2>/dev/null
        rm -rf /tmp/alaunch /tmp/ac-socket
        sleep 5
    fi
done
sleep 3
/usr/apps/com.samsung.indicator/bin/indicator > /tmp/indicator.out 2>&1 &
# launch_app gives up on the answer before a slow first start is over; the app comes up all the same
/usr/bin/launch_app com.samsung.homescreen > /tmp/homescreen.out 2>&1
echo "aemu: Tizen session started"
(sleep 45; show /tmp/x.out /tmp/e.out /tmp/amd.out /tmp/launchpad.out /tmp/homescreen.out /tmp/vconf.out
 echo "----- /tmp/Xorg.log (errors)"; grep -E "\(EE\)|aemu" /tmp/Xorg.log | tail -n 30
 echo "----- processes"; ps ax | cut -c1-150) &
wait $XPID
echo "aemu: the X server ended"
show /tmp/x.out /tmp/Xorg.log
