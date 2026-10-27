/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _QUICK_LOOK_WINDOW_H
#define _QUICK_LOOK_WINDOW_H


#include <Entry.h>
#include <Messenger.h>
#include <Rect.h>
#include <Window.h>


class BBitmap;


namespace BPrivate {


const uint32 kQuickLookShow = 'QLsh';
	// "refs": the entry to preview, "frame": its icon on screen (the first
	// show zooms out of it)
const uint32 kQuickLookClose = 'QLcl';
	// "frame": where to zoom back into (optional); the window is hidden
	// and reused, unless "quit" is true
const uint32 kQuickLookHidden = 'QLhd';
	// sent to the pose view when the user closed the window itself


/*!	A floating preview of the selected entry, toggled with the space bar in
	a Tracker window, like Quick Look in the macOS Finder. It never takes
	the keyboard focus, so arrow keys keep moving the selection (and the
	preview follows), and space or Escape close it again.
*/
class QuickLookWindow : public BWindow {
public:
								QuickLookWindow(BRect screenFrame,
									const BMessenger& poseView);

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();
	virtual	void				DispatchMessage(BMessage* message,
									BHandler* target);

private:
			void				_Show(const entry_ref& ref, BRect iconFrame);
			void				_Close(BRect iconFrame, bool quit);
			void				_SetContent(BView* view, float width,
									float height);
			BBitmap*			_Snapshot(BView* view);
			bool				_Zoom(BBitmap* snapshot, BRect from, BRect to,
									bool opening);
			bool				_Morph(BBitmap* previous, BBitmap* snapshot,
									BRect from, BRect to);
			bool				_ChangePending();

			BMessenger			fPoseView;
			entry_ref			fRef;
			BRect				fIconFrame;
			bool				fOpened;
};


} // namespace BPrivate

using namespace BPrivate;


#endif	// _QUICK_LOOK_WINDOW_H
