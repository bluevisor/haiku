#!/bin/sh
# Run on Haiku after installing the bluevisor system packages. Removes the
# stopgaps those packages make unnecessary, each only when the installed system
# really has the fix (checked in the system files, not assumed):
#   - Quick Look: the private Tracker copy + launch override
#     (~/config/non-packaged/apps/TrackerQuickLook, ~/config/settings/launch/tracker-quicklook)
#   - Wi-Fi menu: the non-packaged NetworkStatus and Network preflet and the
#     boot script that swapped the menu into the Deskbar (wifi-menu-fix)
# Prints what it removed. Takes effect after a reboot.
set -e
NP=$HOME/config/non-packaged
SYS=/boot/system

has() { grep -a -q "$2" "$1" 2>/dev/null; }

if has $SYS/lib/libtracker.so QuickLookWindow; then
	for f in "$HOME/config/settings/launch/tracker-quicklook" "$NP/apps/TrackerQuickLook"; do
		[ -e "$f" ] && rm -rf "$f" && echo "removed $f"
	done
else
	echo "keeping the Quick Look stopgap: the system libtracker has no Quick Look"
fi

if has $SYS/apps/NetworkStatus MergeAccessPoints; then
	for f in "$NP/apps/NetworkStatus" "$NP/preferences/Network" "$NP/bin/wifi-menu-fix"; do
		[ -e "$f" ] && rm -f "$f" && echo "removed $f"
	done
	B=$HOME/config/settings/boot/UserBootscript
	if grep -q wifi-menu-fix "$B" 2>/dev/null; then
		grep -v wifi-menu-fix "$B" > "$B.new" && mv "$B.new" "$B" && echo "removed wifi-menu-fix from UserBootscript"
	fi
	# the stopgap pointed the NetworkStatus type at its own copy
	setmime -set application/x-vnd.Haiku-NetworkStatus -preferredApp $SYS/apps/NetworkStatus >/dev/null 2>&1 || true
else
	echo "keeping the Wi-Fi menu stopgap: the system NetworkStatus has no merge"
fi
sync
