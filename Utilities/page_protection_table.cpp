#include "page_protection_table.h"

#include <algorithm>
#include <vector>

page_protection_table::page_protection_table(apply_fn apply)
	: m_apply(std::move(apply))
{
}

void page_protection_table::set_apply(apply_fn apply)
{
	std::lock_guard lock(m_mutex);
	m_apply = std::move(apply);
}

utils::protection page_protection_table::effective_of(const entry& e) noexcept
{
	if (e.readers_blocked)
	{
		return utils::protection::no;
	}

	if (e.writers_blocked)
	{
		return utils::protection::ro;
	}

	return utils::protection::rw;
}

bool page_protection_table::is_empty(const entry& e) noexcept
{
	return e.readers_blocked == 0 && e.writers_blocked == 0;
}

void page_protection_table::acquire(const utils::address_range32& pages, utils::protection prot)
{
	std::lock_guard lock(m_mutex);
	update(pages, utils::protection::rw, prot);
}

void page_protection_table::release(const utils::address_range32& pages, utils::protection prot)
{
	std::lock_guard lock(m_mutex);
	update(pages, prot, utils::protection::rw);
}

void page_protection_table::release_preserving(const utils::address_range32& pages, utils::protection prot, const utils::address_range32& preserve)
{
	std::lock_guard lock(m_mutex);
	update(pages, prot, utils::protection::rw, preserve.valid() ? &preserve : nullptr);
}

void page_protection_table::change(const utils::address_range32& pages, utils::protection from, utils::protection to)
{
	std::lock_guard lock(m_mutex);
	update(pages, from, to);
}

void page_protection_table::update(const utils::address_range32& pages, utils::protection from, utils::protection to,
	const utils::address_range32* preserve_apply)
{
	if (!pages.valid() || from == to)
	{
		return;
	}

	const auto page_range = pages.to_page_range();

	if (!page_range.valid())
	{
		return;
	}

	const u32 page_size = static_cast<u32>(utils::get_page_size());
	const u32 first = page_range.start;
	const u32 last = page_range.end;

	struct run
	{
		u32 start;
		u32 end;
		utils::protection prot;
	};

	std::vector<run> runs;

	const auto flush = [&](u32 start, u32 end, utils::protection prot)
	{
		if (!runs.empty() && runs.back().end + 1 == start && runs.back().prot == prot)
		{
			runs.back().end = end;
			return;
		}

		runs.push_back({ start, end, prot });
	};

	for (u64 address = first; address <= last; address += page_size)
	{
		const u32 page = static_cast<u32>(address);
		auto it = m_entries.find(page);
		const entry before = it != m_entries.end() ? it->second : entry{};
		const utils::protection old_prot = effective_of(before);

		entry after = before;

		if (from == utils::protection::no && after.readers_blocked)
		{
			--after.readers_blocked;
		}
		else if (from == utils::protection::ro && after.writers_blocked)
		{
			--after.writers_blocked;
		}

		if (to == utils::protection::no)
		{
			if (after.readers_blocked != 0xffff)
			{
				++after.readers_blocked;
			}
		}
		else if (to == utils::protection::ro)
		{
			if (after.writers_blocked != 0xffff)
			{
				++after.writers_blocked;
			}
		}

		if (is_empty(after))
		{
			if (it != m_entries.end())
			{
				m_entries.erase(it);
			}
		}
		else
		{
			if (it != m_entries.end())
			{
				it->second = after;
			}
			else
			{
				m_entries.emplace(page, after);
			}
		}

		const utils::protection new_prot = effective_of(after);
		const u32 page_address = static_cast<u32>(address);
		const bool preserved = preserve_apply && preserve_apply->overlaps(page_address);

		if (new_prot != old_prot && !preserved)
		{
			flush(page_address, static_cast<u32>(address + page_size - 1), new_prot);
		}
	}

	if (m_apply)
	{
		for (const run& r : runs)
		{
			m_apply(utils::address_range32::start_end(r.start, r.end), r.prot);
		}
	}
}

utils::protection page_protection_table::effective(u32 page_start) const
{
	std::lock_guard lock(m_mutex);
	const u32 page = utils::page_start(page_start);
	const auto it = m_entries.find(page);
	return it != m_entries.end() ? effective_of(it->second) : utils::protection::rw;
}

usz page_protection_table::blocked_pages() const
{
	std::lock_guard lock(m_mutex);
	return m_entries.size();
}

void page_protection_table::reset()
{
	std::lock_guard lock(m_mutex);
	m_entries.clear();
}
