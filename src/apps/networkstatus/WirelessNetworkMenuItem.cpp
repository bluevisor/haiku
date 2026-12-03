/*
 * Copyright 2010, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


#include "WirelessNetworkMenuItem.h"

#include <string.h>

#include <Catalog.h>
#include <String.h>

#include "RadioView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "WirelessNetworkMenuItem"


WirelessNetworkMenuItem::WirelessNetworkMenuItem(wireless_network network,
	BMessage* message)
	:
	BMenuItem(network.name, message),
	fNetwork(network)
{
	// Append authentication mode to label
	BString label = B_TRANSLATE("%name% (%authenticationMode%)");
	label.Replace("%name%", network.name, 1);
	label.Replace("%authenticationMode%",
		AuthenticationName(network.authentication_mode), 1);

	SetLabel(label.String());
}


WirelessNetworkMenuItem::~WirelessNetworkMenuItem()
{
}


BString
WirelessNetworkMenuItem::AuthenticationName(int32 mode)
{
	switch (mode) {
		default:
		case B_NETWORK_AUTHENTICATION_NONE:
			return B_TRANSLATE_CONTEXT("open", "Open network");
			break;
		case B_NETWORK_AUTHENTICATION_WEP:
			return B_TRANSLATE_CONTEXT("WEP", "WEP protected network");
			break;
		case B_NETWORK_AUTHENTICATION_WPA:
			return B_TRANSLATE_CONTEXT("WPA", "WPA protected network");
			break;
		case B_NETWORK_AUTHENTICATION_WPA2:
			return B_TRANSLATE_CONTEXT("WPA2", "WPA2 protected network");
			break;
		case B_NETWORK_AUTHENTICATION_EAP:
			return B_TRANSLATE_CONTEXT("EAP", "EAP protected network");
			break;
	}
}


void
WirelessNetworkMenuItem::DrawContent()
{
	DrawRadioIcon();
	BMenuItem::DrawContent();
}


void
WirelessNetworkMenuItem::Highlight(bool isHighlighted)
{
	BMenuItem::Highlight(isHighlighted);
}


void
WirelessNetworkMenuItem::GetContentSize(float* width, float* height)
{
	BMenuItem::GetContentSize(width, height);
	*width += *height + 4;
}


void
WirelessNetworkMenuItem::DrawRadioIcon()
{
	BRect bounds = Frame();
	bounds.left = bounds.right - 4 - bounds.Height();
	bounds.right -= 4;
	bounds.bottom -= 2;

	RadioView::Draw(Menu(), bounds, fNetwork.signal_strength,
		RadioView::DefaultMax());
}


/*static*/ int
WirelessNetworkMenuItem::CompareSignalStrength(const BMenuItem* a,
	const BMenuItem* b)
{
	WirelessNetworkMenuItem* aItem = (WirelessNetworkMenuItem*)a;
	WirelessNetworkMenuItem* bItem = (WirelessNetworkMenuItem*)b;

	wireless_network aNetwork = aItem->Network();
	wireless_network bNetwork = bItem->Network();

	if (aNetwork.signal_strength == bNetwork.signal_strength)
		return strncasecmp(aNetwork.name, bNetwork.name, 32);

	return bNetwork.signal_strength - aNetwork.signal_strength;
}


// Networks weaker than this, on the 0 to 100 scale the menu draws, are not
// listed: they show up in a scan but are too weak to use.
static const uint8 kMinSignalStrength = 6;


/*!	Tidies up scan results for showing them in a menu, in place, and returns
	the new count.
	A network served by several access points comes back from the scan once
	per access point. Those are collapsed into one entry per network (same
	name and same security): the access point we are connected to if there
	is one, the strongest otherwise.
	Networks that are too weak to use, and hidden ones (they have no name to
	show or to pick them by), are left out, unless we are connected to them.
*/
/*static*/ uint32
WirelessNetworkMenuItem::MergeAccessPoints(wireless_network* networks,
	uint32 count, const std::set<BNetworkAddress>& associated)
{
	uint32 merged = 0;

	for (uint32 i = 0; i < count; i++) {
		const wireless_network network = networks[i];
		bool isOurs = associated.find(network.address) != associated.end();

		if (!isOurs && (network.signal_strength < kMinSignalStrength
				|| network.name[0] == '\0')) {
			continue;
		}

		uint32 index = 0;
		for (; index < merged; index++) {
			if (strncmp(networks[index].name, network.name, 32) == 0
				&& networks[index].authentication_mode
					== network.authentication_mode) {
				break;
			}
		}

		if (index == merged) {
			networks[merged++] = network;
			continue;
		}

		wireless_network& kept = networks[index];
		bool keptIsOurs = associated.find(kept.address) != associated.end();
		if (keptIsOurs != isOurs) {
			if (isOurs)
				kept = network;
		} else if (network.signal_strength > kept.signal_strength)
			kept = network;
	}

	return merged;
}
