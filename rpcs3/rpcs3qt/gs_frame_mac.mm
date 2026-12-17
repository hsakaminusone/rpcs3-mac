#include <cstdint>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#import <AppKit/AppKit.h>
#pragma GCC diagnostic pop

// Game Mode only engages when the game window enters the system's native
// fullscreen space.  Qt's window-state call fullscreens the content inside the
// existing window instead, so the game frame routes its fullscreen requests
// through AppKit's toggleFullScreen:.
extern "C" bool rpcs3_gs_frame_toggle_fullscreen(void* view)
{
	NSView* ns_view = static_cast<NSView*>(view);
	NSWindow* window = ns_view ? [ns_view window] : nil;

	if (!window)
	{
		return false;
	}

	[window toggleFullScreen:nil];
	return true;
}

extern "C" bool rpcs3_gs_frame_is_fullscreen(void* view)
{
	NSView* ns_view = static_cast<NSView*>(view);
	NSWindow* window = ns_view ? [ns_view window] : nil;

	if (!window)
	{
		return false;
	}

	return ([window styleMask] & NSWindowStyleMaskFullScreen) != 0;
}
