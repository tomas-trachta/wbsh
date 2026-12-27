/**
 * @file update.cpp
 * @brief `wbsh update` and the opt-in notice about a newer release.
 *
 * The version and the checksums both come from the latest release's
 * SHA256SUMS.txt; downloads go through the curl builtin, so proxy variables
 * apply as they do there.
 */

#include "update.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif /* _WIN32 */

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "commandio.h"
#include "diagnostics.h"
#include "environment.h"
#include "executor.h"
#include "numparse.h"
#include "optscan.h"
#include "pathconv.h"
#include "setup.h"
#include "update_install.h"

#ifndef WBSH_VERSION_MAJOR
#define WBSH_VERSION_MAJOR 0
#define WBSH_VERSION_MINOR 0
#define WBSH_VERSION_PATCH 0
#endif
#define WBSH_VSTR_(x) #x
#define WBSH_VSTR(x)  WBSH_VSTR_(x)
#define WBSH_VERSION_STR \
	WBSH_VSTR(WBSH_VERSION_MAJOR) "." \
	WBSH_VSTR(WBSH_VERSION_MINOR) "." \
	WBSH_VSTR(WBSH_VERSION_PATCH)

namespace wbsh {

	namespace fs = std::filesystem;

	namespace update_detail {

		typedef std::array<int, 3> Version;

		enum UpdateOption { kOptCheck, kOptRefresh };

		struct Release {
			std::string version;
			std::string checksums;
		};

		struct Update {
			Executor&   exec;
			std::string base_url;
			fs::path    work_dir;
			Release     release;
		};

		/// The download folder, gone again whichever way the update ends.
		struct WorkDir {
			fs::path path;

			WorkDir() = default;
			WorkDir(const WorkDir&) = delete;
			WorkDir& operator=(const WorkDir&) = delete;

			~WorkDir() {
				std::error_code ec;
				if (!path.empty()) fs::remove_all(path, ec);
			}
		};

	}  // namespace update_detail

	using update_detail::Release;
	using update_detail::Update;
	using update_detail::Version;
	using update_detail::WorkDir;

	static const char* const kReleasesUrl = "https://github.com/tomas-trachta/wbsh/releases";
	static const char* const kChecksumFile = "SHA256SUMS.txt";
	static const char* const kVersionedPrefix = "wbsh-";
	static const char* const kVersionedSuffix = "-portable-x64.zip";
	static const auto kCheckInterval = std::chrono::hours(24);

#if defined(_M_ARM64)
	static const char* const kArch = "arm64";
#else
	static const char* const kArch = "x64";
#endif

	static int updateError(const std::string& message) {
		std::fprintf(cmdErr(), "wbsh: update: %s\n", message.c_str());
		return 1;
	}

	static bool parseVersion(const std::string& text, Version& out) {
		std::stringstream parts(text);
		std::string part;
		std::size_t count = 0;
		while (std::getline(parts, part, '.')) {
			if (count == out.size() || !parseInt(part, out[count])) return false;
			++count;
		}

		return count == out.size();
	}

	static bool isNewer(const std::string& candidate, const std::string& than) {
		Version left = {};
		Version right = {};
		return parseVersion(candidate, left) && parseVersion(than, right) && left > right;
	}

	static std::string readTextFile(const fs::path& path) {
		std::ifstream file(path, std::ios::binary);
		std::stringstream text;
		text << file.rdbuf();
		return text.str();
	}

	static bool startsWith(const std::string& text, const std::string& prefix) {
		return text.compare(0, prefix.size(), prefix) == 0;
	}

	static bool endsWith(const std::string& text, const std::string& suffix) {
		return text.size() >= suffix.size()
			&& text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

	static std::string versionInFileName(const std::string& name) {
		const std::string prefix = kVersionedPrefix;
		const std::string suffix = kVersionedSuffix;
		if (!startsWith(name, prefix) || !endsWith(name, suffix)) return {};

		const std::string version = name.substr(prefix.size(),
			name.size() - prefix.size() - suffix.size());
		Version parsed = {};
		return parseVersion(version, parsed) ? version : std::string();
	}

	static std::string releaseVersion(const std::string& checksums) {
		std::stringstream words(checksums);
		std::string hash;
		std::string name;
		while (words >> hash >> name) {
			const std::string version = versionInFileName(name);
			if (!version.empty()) return version;
		}

		return {};
	}

	static std::string checksumOf(const std::string& checksums, const std::string& file) {
		std::stringstream words(checksums);
		std::string hash;
		std::string name;
		while (words >> hash >> name) {
			if (name == file || name == "*" + file) return hash;
		}

		return {};
	}

	static bool download(Executor& exec, const std::string& url, const fs::path& target) {
		return exec.callBuiltin("curl", { "-fsSL", "--retry", "2", "--connect-timeout", "15",
			"-o", pathToUtf8(target), url }) == 0;
	}

	static bool makeWorkDir(WorkDir& work) {
		std::error_code ec;
		const fs::path parent = fs::temp_directory_path(ec);
		if (ec) return false;

		const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
		const fs::path candidate = parent / ("wbsh-update-" + std::to_string(ticks));
		if (!fs::create_directory(candidate, ec)) return false;

		work.path = candidate;
		return true;
	}

	static bool fetchRelease(Update& update) {
		const fs::path file = update.work_dir / kChecksumFile;
		const std::string url = update.base_url + "/latest/download/" + kChecksumFile;
		if (!download(update.exec, url, file)) return false;

		update.release.checksums = readTextFile(file);
		update.release.version = releaseVersion(update.release.checksums);
		return !update.release.version.empty();
	}

	static bool matchesChecksum(Update& update, const fs::path& file, const std::string& hash) {
		const fs::path list = update.work_dir / "expected.txt";
		std::ofstream out(list, std::ios::binary);
		out << hash << "  " << file.generic_u8string() << "\n";
		out.close();
		if (out.fail()) return false;

		return update.exec.callBuiltin("sha256sum",
			{ "--check", "--status", pathToUtf8(list) }) == 0;
	}

	static int updateProduct(Update& update, const InstalledProduct& product) {
		const std::string& version = update.release.version;
		const std::string file = product.name + "-setup-" + kArch + ".exe";
		const std::string hash = checksumOf(update.release.checksums, file);
		if (hash.empty()) return updateError("the release has no checksum for " + file);

		std::fprintf(cmdOut(), "Updating %s %s to %s\n", product.name.c_str(),
			product.version.c_str(),
			version.c_str());
		std::fflush(cmdOut());

		const fs::path setup = update.work_dir / file;
		if (!download(update.exec, update.base_url + "/download/v" + version + "/" + file, setup)) {
			return updateError("cannot download " + file);
		}

		if (!matchesChecksum(update, setup, hash)) {
			return updateError(file + " does not match its checksum; nothing was installed");
		}

		std::string error;
		if (!installOver(product, setup, error)) return updateError(error);

		return 0;
	}

	static bool isInstalled(const fs::path& program,
			const std::vector<InstalledProduct>& products) {
		for (const InstalledProduct& product : products) {
			if (isInsideFolder(program, product.folder)) return true;
		}

		return false;
	}

	static std::string scoopAppName(const fs::path& program) {
		const std::string path = program.generic_u8string();
		const std::string marker = "/scoop/apps/";
		const std::size_t at = path.find(marker);
		if (at == std::string::npos) return {};

		const std::size_t start = at + marker.size();
		return path.substr(start, path.find('/', start) - start);
	}

	static int explainManualUpdate(const Update& update, const fs::path& self) {
		const std::string& version = update.release.version;
		const std::string app = scoopAppName(self);
		if (!app.empty()) {
			std::fprintf(cmdOut(),
				"wbsh %s is available. Scoop manages this copy; run: scoop update %s\n",
				version.c_str(), app.c_str());
			return 1;
		}

		std::fprintf(cmdOut(),
			"wbsh %s is available, but no installer put this copy here. Get the ZIP:\n"
			"%s/download/v%s/wbsh-%s-portable-%s.zip\n", version.c_str(), update.base_url.c_str(),
			version.c_str(), version.c_str(), kArch);
		return 1;
	}

	static void reportOtherCopies(Executor& exec, const std::vector<InstalledProduct>& products) {
		for (const std::string& dir : splitPathList(exec.env().get("PATH"))) {
			if (dir.empty()) continue;

			std::error_code ec;
			const fs::path program = utf8ToPath(PathConv().toWin32(dir)) / "wbsh.exe";
			if (!fs::is_regular_file(program, ec) || isInstalled(program, products)) continue;

			std::fprintf(cmdOut(), "Not updated: %s (%s), another copy on PATH\n",
				pathToUtf8(program).c_str(), programVersion(program).c_str());
		}
	}

	static int updateInstalled(Update& update, const std::vector<InstalledProduct>& products) {
		int status = 0;
		bool changed = false;
		for (const InstalledProduct& product : products) {
			if (!isNewer(update.release.version, product.version)) continue;

			if (updateProduct(update, product) == 0) changed = true;
			else                                     status = 1;
		}

		reportOtherCopies(update.exec, products);
		if (changed) std::fputs("Done. Open shells keep the old version until they are restarted.\n", cmdOut());
		else if (status == 0) std::fputs("Everything installed is up to date.\n", cmdOut());
		return status;
	}

	static int reportCheck(const std::string& latest) {
		if (isNewer(latest, WBSH_VERSION_STR)) {
			std::fprintf(cmdOut(),
				"wbsh %s is available, this is %s. Run `wbsh update` to install it.\n",
				latest.c_str(), WBSH_VERSION_STR);
			return 0;
		}

		std::fputs("wbsh " WBSH_VERSION_STR " is up to date.\n", cmdOut());
		return 0;
	}

	static fs::path latestVersionFile(const Environment& env) {
		const std::string base = env.get("LOCALAPPDATA");
		if (base.empty()) return {};

		return utf8ToPath(PathConv().toWin32(base)) / "wbsh" / "latest-version";
	}

	static void rememberLatest(const Environment& env, const std::string& version) {
		const fs::path file = latestVersionFile(env);
		if (file.empty()) return;

		std::error_code ec;
		fs::create_directories(file.parent_path(), ec);
		std::ofstream(file, std::ios::binary) << version << "\n";
	}

	static int refreshLatest(Update& update) {
		if (!fetchRelease(update)) return 1;

		rememberLatest(update.exec.env(), update.release.version);
		return 0;
	}

	static int checkOrInstall(Update& update, bool check_only) {
		if (!fetchRelease(update)) return updateError("cannot read the latest release");

		const std::string& latest = update.release.version;
		rememberLatest(update.exec.env(), latest);
		if (check_only) return reportCheck(latest);

		const fs::path self = utf8ToPath(selfExecutablePath());
		const std::vector<InstalledProduct> products = installedProducts();
		if (isInstalled(self, products)) return updateInstalled(update, products);
		if (!isNewer(latest, WBSH_VERSION_STR)) return reportCheck(latest);

		return explainManualUpdate(update, self);
	}

	static bool hasOption(const OptScanResult& scan, int id) {
		for (const OptHit& hit : scan.hits) {
			if (hit.id == id) return true;
		}

		return false;
	}

	static std::string releasesUrl(const Environment& env) {
		const std::string override_url = env.get("WBSH_UPDATE_URL");
		return override_url.empty() ? std::string(kReleasesUrl) : override_url;
	}

	int runUpdate(const std::vector<std::string>& args) {
		static const std::vector<OptDef> kOptions = {
			{ update_detail::kOptCheck, 0, "check", OptArg::None },
			{ update_detail::kOptRefresh, 0, "refresh", OptArg::None },
		};
		OptScanResult scan;
		if (!scanOptions("update", args, kOptions, scan)) return 2;
		if (!scan.operands.empty()) {
			updateError("extra operand '" + scan.operands.front() + "'");
			return 2;
		}

		Environment env;
		prepareEnv(env);
		const DiagnosticsBinding diagnostics(env);
		Executor exec(env);

		WorkDir work;
		if (!makeWorkDir(work)) return updateError("cannot create a temporary folder");

		Update update{ exec, releasesUrl(env), work.path, {} };
		if (hasOption(scan, update_detail::kOptRefresh)) return refreshLatest(update);

		return checkOrInstall(update, hasOption(scan, update_detail::kOptCheck));
	}

	static bool checkIsDue(const fs::path& file) {
		std::error_code ec;
		const fs::file_time_type checked = fs::last_write_time(file, ec);
		return ec || fs::file_time_type::clock::now() - checked > kCheckInterval;
	}

	// Stamped before the check, so that being offline does not mean one try
	// for every new shell.
	static void stampCheck(const fs::path& file) {
		std::error_code ec;
		fs::create_directories(file.parent_path(), ec);
		std::ofstream(file, std::ios::binary | std::ios::app).close();
		fs::last_write_time(file, fs::file_time_type::clock::now(), ec);
	}

	static void startBackgroundCheck() {
#ifdef _WIN32
		const std::wstring self = utf8ToWide(selfExecutablePath());
		std::wstring command = L"\"" + self + L"\" --update --refresh";
		STARTUPINFOW startup = {};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process = {};
		if (::CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE,
				CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) == 0) {
			return;
		}

		::CloseHandle(process.hThread);
		::CloseHandle(process.hProcess);
#endif /* _WIN32 */
	}

	static std::string rememberedVersion(const fs::path& file) {
		std::stringstream text(readTextFile(file));
		std::string version;
		text >> version;
		return version;
	}

	void announceUpdate(const Environment& env) {
		const std::string wanted = env.get("WBSH_UPDATE_CHECK");
		if (wanted.empty() || wanted == "0") return;

		const fs::path file = latestVersionFile(env);
		if (file.empty()) return;

		const std::string latest = rememberedVersion(file);
		if (isNewer(latest, WBSH_VERSION_STR)) {
			std::fprintf(cmdOut(), "wbsh %s is available. Run `wbsh update` to install it.\n",
				latest.c_str());
		}

		if (!checkIsDue(file)) return;

		stampCheck(file);
		startBackgroundCheck();
	}

}  // namespace wbsh
