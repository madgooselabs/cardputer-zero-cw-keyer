#!/usr/bin/env bash
#
# cw-usb-gadget.sh up|down  —  USB HID keyboard gadget for the CW keyer.
#
# Creates a configfs USB gadget exposing a single boot-protocol HID keyboard,
# so the CardputerZero shows up to a host PC as a keyboard and the keyer app
# can type decoded CW by writing reports to /dev/hidg0.
#
# Requires root (configfs). Needs USB device mode (dtoverlay=dwc2 in
# /boot/firmware/config.txt — a controller then appears under /sys/class/udc).
#
# The stock image binds an adb gadget to the same controller; only one gadget
# can be bound at a time, so `up` stops it and `down` restores it.
#
#   sudo ./cw-usb-gadget.sh up      # take the USB port as a keyboard
#   sudo ./cw-usb-gadget.sh down    # tear down, give the port back to adb
set -u

GADGET=/sys/kernel/config/usb_gadget/cwkeyer
CONFIGFS=/sys/kernel/config
VENDOR_UNITS="cardputer-adb-hotplug.service adbd.service"
HIDG_NODE=/dev/hidg0
ACM_NODE=/dev/ttyGS0

die() { echo "cw-usb-gadget: $*" >&2; exit 1; }
require_root() { [ "$(id -u)" = "0" ] || die "must run as root"; }

udc_name() { ls /sys/class/udc 2>/dev/null | head -n1; }

pause_adb() {
    for u in $VENDOR_UNITS; do systemctl stop "$u" 2>/dev/null || true; done
    # Unbind any other gadget currently holding the UDC.
    local udc; udc="$(udc_name)"
    for g in "$CONFIGFS"/usb_gadget/*; do
        [ -d "$g" ] || continue
        [ "$g" = "$GADGET" ] && continue
        if [ "$(cat "$g/UDC" 2>/dev/null)" = "$udc" ]; then
            echo "" > "$g/UDC" 2>/dev/null || true
        fi
    done
}

cmd_up() {
    require_root
    modprobe libcomposite 2>/dev/null || true
    mountpoint -q "$CONFIGFS" || mount -t configfs none "$CONFIGFS" 2>/dev/null || true
    [ -d "$CONFIGFS/usb_gadget" ] || die "kernel has no USB gadget support (libcomposite)"

    local udc=""   # at boot the controller may not be ready yet; wait briefly
    for _ in $(seq 1 10); do udc="$(udc_name)"; [ -n "$udc" ] && break; sleep 0.5; done
    [ -n "$udc" ] || die "no UDC found — is dtoverlay=dwc2 set and the port in device mode?"

    # Already created on a previous run: make sure it's actually bound and the
    # nodes are writable, rather than assuming a left-over dir means "up". This
    # recovers a half-configured gadget instead of silently doing nothing.
    if [ -d "$GADGET" ]; then
        if [ -z "$(cat "$GADGET/UDC" 2>/dev/null)" ]; then
            pause_adb
            echo "$udc" > "$GADGET/UDC" 2>/dev/null || die "failed to bind UDC $udc"
        fi
        for _ in 1 2 3 4 5; do [ -e "$HIDG_NODE" ] && break; sleep 0.2; done
        [ -e "$HIDG_NODE" ] && chmod 0666 "$HIDG_NODE"
        [ -e "$ACM_NODE" ]  && chmod 0666 "$ACM_NODE"
        echo "cw-usb-gadget: up on $(cat "$GADGET/UDC" 2>/dev/null) -> $HIDG_NODE, $ACM_NODE"
        exit 0
    fi

    pause_adb

    mkdir -p "$GADGET"
    echo 0x1d6b > "$GADGET/idVendor"    # Linux Foundation
    echo 0x0104 > "$GADGET/idProduct"   # Multifunction Composite Gadget
    echo 0x0200 > "$GADGET/bcdUSB"      # USB 2.0
    echo 0x0100 > "$GADGET/bcdDevice"

    mkdir -p "$GADGET/strings/0x409"
    echo "$(cat /etc/machine-id 2>/dev/null | cut -c1-16)" > "$GADGET/strings/0x409/serialnumber"
    echo "CardputerZero" > "$GADGET/strings/0x409/manufacturer"
    echo "CW Keyer"      > "$GADGET/strings/0x409/product"

    # HID boot keyboard function.
    local F="$GADGET/functions/hid.usb0"
    mkdir -p "$F"
    echo 1 > "$F/protocol"        # 1 = keyboard
    echo 1 > "$F/subclass"        # 1 = boot interface
    echo 8 > "$F/report_length"   # 8-byte reports
    # Standard 63-byte boot-keyboard report descriptor.
    printf '\x05\x01\x09\x06\xa1\x01\x05\x07\x19\xe0\x29\xe7\x15\x00\x25\x01\x75\x01\x95\x08\x81\x02\x95\x01\x75\x08\x81\x01\x95\x05\x75\x01\x05\x08\x19\x01\x29\x05\x91\x02\x95\x01\x75\x03\x91\x01\x95\x06\x75\x08\x15\x00\x25\x65\x05\x07\x19\x00\x29\x65\x81\x00\xc0' > "$F/report_desc"

    # CDC-ACM serial function (decoded text, or RTS keying in raw mode).
    mkdir -p "$GADGET/functions/acm.usb0"

    mkdir -p "$GADGET/configs/c.1/strings/0x409"
    echo "CW Keyer HID+ACM" > "$GADGET/configs/c.1/strings/0x409/configuration"
    echo 250 > "$GADGET/configs/c.1/MaxPower"
    ln -sf "$F" "$GADGET/configs/c.1/hid.usb0"
    ln -sf "$GADGET/functions/acm.usb0" "$GADGET/configs/c.1/acm.usb0"

    echo "$udc" > "$GADGET/UDC" || die "failed to bind UDC $udc"

    # Let the nodes appear, then make them writable by the launcher user.
    for _ in 1 2 3 4 5; do [ -e "$HIDG_NODE" ] && break; sleep 0.2; done
    [ -e "$HIDG_NODE" ]  && chmod 0666 "$HIDG_NODE"
    [ -e "$ACM_NODE" ]   && chmod 0666 "$ACM_NODE"
    echo "cw-usb-gadget: up on $udc -> $HIDG_NODE, $ACM_NODE"
}

cmd_down() {
    require_root
    if [ -d "$GADGET" ]; then
        echo "" > "$GADGET/UDC" 2>/dev/null || true
        rm -f "$GADGET/configs/c.1/hid.usb0" "$GADGET/configs/c.1/acm.usb0" 2>/dev/null || true
        rmdir "$GADGET/configs/c.1/strings/0x409" 2>/dev/null || true
        rmdir "$GADGET/configs/c.1" 2>/dev/null || true
        rmdir "$GADGET/functions/hid.usb0" "$GADGET/functions/acm.usb0" 2>/dev/null || true
        rmdir "$GADGET/strings/0x409" 2>/dev/null || true
        rmdir "$GADGET" 2>/dev/null || true
    fi
    # Give the controller back to the stock adb gadget.
    for u in $VENDOR_UNITS; do systemctl start "$u" 2>/dev/null || true; done
    echo "cw-usb-gadget: down"
}

cmd_status() {
    # Node check needs no root; the configfs fallback does.
    if [ -e "$HIDG_NODE" ] || [ -e "$ACM_NODE" ]; then
        echo "up: nodes present ($HIDG_NODE $ACM_NODE)"
    elif [ -d "$GADGET" ] && [ -n "$(cat "$GADGET/UDC" 2>/dev/null)" ]; then
        echo "up: bound to $(cat "$GADGET/UDC" 2>/dev/null), nodes not present yet"
    else
        echo "down"
    fi
}

case "${1:-}" in
    up)     cmd_up ;;
    down)   cmd_down ;;
    status) cmd_status ;;
    *)      die "usage: $0 up|down|status" ;;
esac
