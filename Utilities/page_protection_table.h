#pragma once

#include "address_range.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_map>

// One owner for page protection (design §7.2, C4-4).
//
// Every client says what protection it needs for a page range.  The table
// counts the clients and sets the effective protection: `no` when any client
// blocks reads, else `ro` when any client blocks writes, else `rw`.  A page's
// protection is changed only when the effective value changes, and adjacent
// pages with the same result are passed to mprotect as one range.
//
// The addresses are the range keys the clients use (guest page addresses for
// the RSX cache).  The apply callback maps them to host memory.  An empty
// callback makes the table a planner for tests.
class page_protection_table
{
public:
	using apply_fn = std::function<void(utils::address_range32, utils::protection)>;

	page_protection_table() = default;
	explicit page_protection_table(apply_fn apply);

	void set_apply(apply_fn apply);

	// A client takes or gives up its hold on these pages.
	void acquire(const utils::address_range32& pages, utils::protection prot);
	void release(const utils::address_range32& pages, utils::protection prot);

	// Release a hold while leaving the current host protection untouched on
	// pages that belong to `preserve`.  The hold is still forgotten so a later
	// acquire applies the next effective protection.  Used for the unmap and
	// reprotect paths, where the faulting page must not be passed to mprotect.
	void release_preserving(const utils::address_range32& pages, utils::protection prot, const utils::address_range32& preserve);

	// One client changes its own hold from one protection to another.
	void change(const utils::address_range32& pages, utils::protection from, utils::protection to);

	// Effective protection of one page.  An unknown page is writable.
	utils::protection effective(u32 page_start) const;

	// Number of pages with at least one hold.
	usz blocked_pages() const;

	// Forget every hold without calling mprotect.  Used when the owning cache
	// is destroyed and its memory is already released.
	void reset();

private:
	struct entry
	{
		u16 readers_blocked = 0;
		u16 writers_blocked = 0;
	};

	static utils::protection effective_of(const entry& e) noexcept;
	static bool is_empty(const entry& e) noexcept;

	void update(const utils::address_range32& pages, utils::protection from, utils::protection to,
		const utils::address_range32* preserve_apply = nullptr);

	std::unordered_map<u32, entry> m_entries;
	apply_fn m_apply;
	mutable std::mutex m_mutex;
};
