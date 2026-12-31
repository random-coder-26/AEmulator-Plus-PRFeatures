#!/bin/sh
# Added for AEmulator Plus, 2026-12-30. GPL-3.0.
# Stands in for systemd on a Tizen 2.2 watch (Galaxy Gear, SM-V700): X with the engine's drivers, the D-Bus buses, Enlightenment,
# Tizen's application manager, then the watch's clock. The app starts this as the VM's one service.
export PATH=/bin:/usr/bin:/sbin:/usr/sbin
. /etc/profile >/dev/null 2>&1
export PATH=/bin:/usr/bin:/sbin:/usr/sbin
export DISPLAY=:0 HOME=/opt/home/app XDG_RUNTIME_DIR=/tmp LANG=en_US.UTF-8
export ELM_ENGINE=software_x11 ECORE_EVAS_ENGINE=software_x11 ELM_ACCEL=none ELM_PROFILE=wearable
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/aemu-system-bus DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/aemu-session-bus

# The watch's OpenGL is Samsung's Mali driver, which aborts the program that loads it on any other GPU (the launcher, on an
# Adreno: "UMP: ump_arch_open() failed"). Evas's GL engine is moved out of its reach, so programs draw in software.
if [ -d /usr/lib/evas/modules/engines/gl_x11 ]; then
    mv /usr/lib/evas/modules/engines/gl_x11 /usr/lib/evas/modules/gl_x11.aemu-off
fi
rm -rf /tmp/.X0-lock /tmp/.X11-unix /tmp/.launchpad* /tmp/alaunch /tmp/amd_ready /tmp/.wm_ready /tmp/aemu-system-bus /tmp/aemu-session-bus /var/run/memory
rm -f /tmp/.tX0-lock /tmp/Xorg.log /tmp/*.out /tmp/dlog.txt
echo "console=tty0 root=/dev/mmcblk0p13 rootwait rw" > /opt/aemu/cmdline
mkdir -p /tmp/.X11-unix /var/run/dbus /var/log /var/xkb /run/dbus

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
sleep 3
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
vset() { /usr/bin/vconftool set -t "$1" "$2" "$3" -f >> /tmp/vconf.out 2>&1; }
vset int memory/pm/state 1
vset string db/menu_widget/language en_US.UTF-8
vset string db/menu_widget/regionformat en_US.UTF-8
# the watch has not been paired with a phone: without this the setup wizard takes the screen and waits for one
vset bool db/setup_wizard/first_boot 0
vset int memory/setup_wizard/state 0

[ -x /usr/bin/xrdb ] && /usr/bin/xrdb -load -nocpp /etc/X11/Xresources > /tmp/xrdb.out 2>&1
[ -x /usr/bin/xmodmap ] && [ -f /etc/X11/Xmodmap ] && /usr/bin/xmodmap /etc/X11/Xmodmap > /tmp/xmodmap.out 2>&1
[ -r /etc/sysconfig/enlightenment ] && . /etc/sysconfig/enlightenment
/usr/bin/enlightenment_start -profile samsung -i-really-know-what-i-am-doing-and-accept-full-responsibility-for-it > /tmp/e.out 2>&1 &
sleep 10
export AUL_PID=$$
mkdir -p /tmp/alaunch && chmod 1777 /tmp/alaunch
/usr/bin/launchpad_preloading_preinitializing_daemon "                                                                                                                                  " > /tmp/launchpad.out 2>&1 &
sleep 3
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
        rm -rf /tmp/alaunch/* /tmp/ac-socket
        sleep 5
    fi
done
sleep 3
# The region package (csc.img, at /opt/system/csc). The watch sets itself up from it on its first boot and restarts; here the
# set-up runs once and the session goes on.
# (the watch has no "timeout" command)
limited() {
    t=$1; shift
    "$@" > /tmp/csc.out 2>&1 &
    p=$!; n=0
    while kill -0 $p 2>/dev/null && [ $n -lt $t ]; do sleep 1; n=$((n+1)); done
    kill -9 $p 2>/dev/null
    wait $p
}
CSC=/opt/system/csc/mps/CSC/SW_Configuration.xml
if [ -e $CSC ]; then
    if [ ! -e /opt/system/csc-default/SW_Configuration.xml ]; then
        ver=$(sed -n 's/.*<CSCVersion>\(.*\)<\/CSCVersion>.*/\1/p' $CSC | cut -c1-5)
        mkdir -p /opt/system/csc-default/output
        limited 120 /usr/bin/csc-util --cmboot full $ver
        rc=$?
        echo "aemu: CSC $ver set-up ended with code $rc"
        [ $rc = 0 ] && cp -f $CSC /opt/system/csc-default/
    else
        limited 60 /usr/bin/csc-feature-util --boot
    fi
fi
HOMEAPP=${AEMU_HOME_APP:-com.samsung.w-launcher-app}
/usr/bin/launch_app $HOMEAPP > /tmp/home.out 2>&1
echo "aemu: Tizen session started"

# (ps lists nothing on some phones, so /proc is read directly)
programs() {
    for f in /proc/[0-9]*/cmdline; do
        c=$(tr '\0' ' ' < $f 2>/dev/null | cut -c1-160)
        [ -n "$c" ] && { p=${f%/cmdline}; echo "${p#/proc/} $c"; }
    done 2>/dev/null
}
report() {
    echo "===== aemu report after $1 s"
    show /tmp/x.out /tmp/e.out /tmp/amd.out /tmp/launchpad.out /tmp/home.out /tmp/vconf.out /tmp/csc.out
    echo "----- home app in dlog"
    grep -a -E 'w-launcher|crash|SIG|Segm' /tmp/dlog.txt | tail -n 60 | cut -c1-240
    echo "----- /tmp/Xorg.log (errors)"
    grep -E "\(EE\)|aemu" /tmp/Xorg.log | tail -n 30
    echo "----- programs"
    programs
}
(
    t=0; again=0
    for step in 10 10 20 30 60; do
        sleep $step; t=$((t+step))
        report $t
        if [ $again -lt 2 ] && ! programs | grep -q w-launcher-app; then
            again=$((again+1))
            echo "aemu: the home app is not running; starting it again ($again)"
            /usr/bin/launch_app $HOMEAPP >> /tmp/home.out 2>&1
        fi
    done
) &
wait $XPID
echo "aemu: the X server ended"
show /tmp/x.out /tmp/Xorg.log
