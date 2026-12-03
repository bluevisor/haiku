#!/bin/sh
# Run on Haiku after installing the bluevisor system packages. Removes the
# stopgaps those packages make unnecessary, each only when the installed system
# really has the fix (checked in the system files, not assumed):
#   - Quick Look: the private Tracker copy + launch override
#     (~/config/non-packaged/apps/TrackerQuickLook, ~/config/settings/launch/tracker-quicklook)
#   - Wi-Fi menu: the non-packaged NetworkStatus and Network preflet and the
#     boot script that swapped the menu into the Deskbar (wifi-menu-fix)
#   - RTL8821CU: the stand-alone realtekwifi8821c driver and its firmware in
#     /boot/system/non-packaged (the system realtekwifi drives the chip now)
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
	# The Deskbar held the stopgap's copy; with that file gone it drops the
	# network icon for good. Put the system one in (no-op when it is there).
	if ! desklink --list 2>/dev/null | grep -q NetworkStatus; then
		$SYS/apps/NetworkStatus --deskbar >/dev/null 2>&1 && echo "added the system NetworkStatus to the Deskbar"
	fi
else
	echo "keeping the Wi-Fi menu stopgap: the system NetworkStatus has no merge"
fi
SNP=/boot/system/non-packaged
if has $SYS/add-ons/kernel/drivers/bin/realtekwifi rtwn-rtl8821cufw \
		&& [ -f $SYS/data/firmware/realtekwifi/rtwn-rtl8821cufw.ucode ]; then
	for f in $SNP/add-ons/kernel/drivers/dev/net/realtekwifi8821c \
			$SNP/add-ons/kernel/drivers/bin/realtekwifi8821c \
			$SNP/data/firmware/realtekwifi/rtwn-rtl8821cufw.ucode; do
		[ -e "$f" ] || [ -L "$f" ] || continue
		rm -f "$f" && echo "removed $f"
	done
else
	echo "keeping the stand-alone RTL8821CU driver: the system realtekwifi lacks it"
fi
sync
