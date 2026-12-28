#include <cstdint>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#import <AppKit/AppKit.h>
#pragma GCC diagnostic pop

namespace
{
	struct fullscreen_observer
	{
		id enter = nil;
		id exit = nil;
	};
} // namespace

// Game Mode only engages when the game window enters the system's native
// fullscreen space.  Qt's window-state call fullscreens the content inside the
// existing window instead, so the game frame routes its fullscreen requests
// through AppKit's toggleFullScreen:.
//
// Returns -1 when the window cannot take the request (the caller falls back to
// Qt), 0 when the window is already in the requested state, and 1 when a
// transition was started.
extern "C" int rpcs3_gs_frame_set_fullscreen(void* view, bool fullscreen)
{
	NSView* ns_view = static_cast<NSView*>(view);
	NSWindow* window = ns_view ? [ns_view window] : nil;

	if (!window || ![window isVisible])
	{
		return -1;
	}

	const bool is_fullscreen = ([window styleMask] & NSWindowStyleMaskFullScreen) != 0;

	if (is_fullscreen == fullscreen)
	{
		return 0;
	}

	[window setCollectionBehavior:[window collectionBehavior] | NSWindowCollectionBehaviorFullScreenPrimary];
	[window toggleFullScreen:nil];
	return 1;
}

extern "C" void* rpcs3_gs_frame_observe_fullscreen(void* view, void (*callback)(void*), void* context)
{
	NSView* ns_view = static_cast<NSView*>(view);
	NSWindow* window = ns_view ? [ns_view window] : nil;

	if (!window || !callback)
	{
		return nullptr;
	}

	NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
	NSOperationQueue* queue = [NSOperationQueue mainQueue];
	auto* observer = new fullscreen_observer();

	observer->enter = [center addObserverForName:NSWindowDidEnterFullScreenNotification object:window queue:queue
		usingBlock:^(NSNotification* notification)
		{
			(void)notification;
			callback(context);
		}];
	observer->exit = [center addObserverForName:NSWindowDidExitFullScreenNotification object:window queue:queue
		usingBlock:^(NSNotification* notification)
		{
			(void)notification;
			callback(context);
		}];

	return observer;
}

extern "C" void rpcs3_gs_frame_unobserve_fullscreen(void* handle)
{
	auto* observer = static_cast<fullscreen_observer*>(handle);

	if (!observer)
	{
		return;
	}

	NSNotificationCenter* center = [NSNotificationCenter defaultCenter];

	if (observer->enter)
	{
		[center removeObserver:observer->enter];
	}

	if (observer->exit)
	{
		[center removeObserver:observer->exit];
	}

	delete observer;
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
