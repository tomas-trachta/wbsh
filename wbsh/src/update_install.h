#pragma once

/**
 * @file update_install.h
 * @brief The installed copies of wbsh and wbshterm, and running an installer over one.
 */

#include <filesystem>
#include <string>
#include <vector>

namespace wbsh {

	struct InstalledProduct {
		std::string           name;       ///< `wbsh` or `wbshterm`, as in the release's file names.
		std::filesystem::path folder;
		std::string           version;
	};

	/// The products whose installers registered themselves for this user.
	std::vector<InstalledProduct> installedProducts();

	bool isInsideFolder(const std::filesystem::path& file, const std::filesystem::path& folder);

	/// The version resource of @p program as `1.2.3`, empty without one.
	std::string programVersion(const std::filesystem::path& program);

	/// Copies the wbsh.exe @p self to @p bash, with the DLLs it needs. A copy that
	/// is running is moved aside, and everything is put back when a file cannot be written.
	bool copyAsBash(const std::filesystem::path& self, const std::filesystem::path& bash);

	/// Runs @p setup without a window over @p product. Programs of the product
	/// may be running: their files are moved aside first, and moved back when
	/// the installer fails. False with the reason in @p out_error.
	bool installOver(const InstalledProduct& product, const std::filesystem::path& setup,
		std::string& out_error);

}  // namespace wbsh
