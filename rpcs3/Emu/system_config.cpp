#include "stdafx.h"
#include "system_config.h"

#include "util/yaml.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <random>

LOG_CHANNEL(cfg_log, "CFG");

cfg_root g_cfg{};
cfg_root g_backup_cfg{};

namespace
{
	constexpr const char* legacy_fast_math_key = "Disable MSL Fast Math";
	constexpr const char* math_mode_key = "Metal Shader Math Mode";
	constexpr const char* legacy_budget_key = "Metal GPU memory budget (MB)";
	constexpr const char* vram_limit_key = "VRAM allocation limit (MB)";

	bool parse_legacy_bool(const YAML::Node& node, bool& out)
	{
		if (!node || !node.IsScalar())
		{
			return false;
		}

		std::string text = node.Scalar();
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c)
		{
			return static_cast<char>(std::tolower(c));
		});

		if (text == "true" || text == "yes" || text == "1" || text == "on")
		{
			out = true;
			return true;
		}

		if (text == "false" || text == "no" || text == "0" || text == "off")
		{
			out = false;
			return true;
		}

		return false;
	}

	bool parse_legacy_u64(const YAML::Node& node, u64& out)
	{
		if (!node || !node.IsScalar())
		{
			return false;
		}

		const std::string& text = node.Scalar();
		if (text.empty())
		{
			return false;
		}

		char* end = nullptr;
		errno = 0;
		const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
		if (errno != 0 || end == text.c_str() || *end != '\0')
		{
			return false;
		}

		out = static_cast<u64>(value);
		return true;
	}
} // namespace

bool migrate_legacy_config_yaml(YAML::Node& root)
{
	if (!root || !root.IsMap())
	{
		return false;
	}

	YAML::Node video = root["Video"];
	if (!video || !video.IsMap())
	{
		return false;
	}

	const YAML::Node& video_view = video;
	bool changed = false;

	if (YAML::Node legacy = video_view[legacy_fast_math_key])
	{
		bool disable_fast_math = false;
		if (parse_legacy_bool(legacy, disable_fast_math))
		{
			if (disable_fast_math)
			{
				if (!video_view[math_mode_key])
				{
					video[math_mode_key] = "Safe";
					cfg_log.notice("Migrated Video/%s=true to Video/%s=Safe", legacy_fast_math_key, math_mode_key);
				}
				else
				{
					cfg_log.notice("Removed legacy Video/%s; Video/%s is already set", legacy_fast_math_key, math_mode_key);
				}
			}
			else
			{
				cfg_log.notice("Removed legacy Video/%s=false; the default math mode applies", legacy_fast_math_key);
			}
		}
		else
		{
			cfg_log.warning("Removed legacy Video/%s with an unreadable value", legacy_fast_math_key);
		}

		video.remove(legacy_fast_math_key);
		changed = true;
	}

	if (YAML::Node legacy = video_view[legacy_budget_key])
	{
		const YAML::Node vk_view = video_view["Vulkan"];
		const bool has_vk = vk_view && vk_view.IsMap();
		const bool has_limit = has_vk && static_cast<bool>(vk_view[vram_limit_key]);

		u64 budget = 0;
		if (!parse_legacy_u64(legacy, budget))
		{
			cfg_log.warning("Removed legacy Video/%s with an unreadable value", legacy_budget_key);
		}
		else if (budget == 0)
		{
			cfg_log.notice("Removed legacy Video/%s=0; the automatic limit applies", legacy_budget_key);
		}
		else if (has_limit)
		{
			cfg_log.notice("Removed legacy Video/%s; Video/Vulkan/%s is already set", legacy_budget_key, vram_limit_key);
		}
		else
		{
			const u64 limit = std::clamp<u64>(budget, 256, 65536);
			if (!has_vk)
			{
				video["Vulkan"] = YAML::Node(YAML::NodeType::Map);
			}
			YAML::Node vk = video["Vulkan"];
			vk[vram_limit_key] = limit;
			cfg_log.notice("Migrated Video/%s=%llu to Video/Vulkan/%s=%llu", legacy_budget_key, static_cast<unsigned long long>(budget),
				vram_limit_key, static_cast<unsigned long long>(limit));
		}

		video.remove(legacy_budget_key);
		changed = true;
	}

	return changed;
}

std::string migrate_legacy_config_string(std::string_view value)
{
	if (value.find(legacy_fast_math_key) == std::string_view::npos && value.find(legacy_budget_key) == std::string_view::npos)
	{
		return std::string(value);
	}

	auto [root, error] = yaml_load(std::string(value));
	if (!error.empty() || !migrate_legacy_config_yaml(root))
	{
		return std::string(value);
	}

	YAML::Emitter out;
	out << root;
	return {out.c_str(), out.size()};
}

bool cfg_root::from_string(std::string_view value, bool dynamic)
{
	const std::string migrated = migrate_legacy_config_string(value);
	return cfg::node::from_string(migrated, dynamic);
}

std::string cfg_root::node_sys::get_random_system_name()
{
	std::srand(static_cast<u32>(std::time(nullptr)));
	return "RPCS3-" + std::to_string(100 + std::rand() % 899);
}

u128 cfg_root::node_sys::get_random_psid()
{
	// Generate seed for each 32-bits for maximum entropy using Standard Library
	std::uniform_int_distribution<u32> uniform_dist;
	std::mt19937 prng;

	u128 result{};
	prng.seed(std::random_device()()), result += u128{uniform_dist(prng)} << 0;
	prng.seed(std::random_device()()), result += u128{uniform_dist(prng)} << 32;
	prng.seed(std::random_device()()), result += u128{uniform_dist(prng)} << 64;
	prng.seed(std::random_device()()), result += u128{uniform_dist(prng)} << 96;

	return result;
}
