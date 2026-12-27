/**
 * @file coreutils_identity.cpp
 * @brief Who and where: `whoami`, `logname`, `id`, `groups`, `hostname`,
 *        `uname`, `nproc`.
 */

#include "coreutils_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "fileowner.h"
#include "numparse.h"
#include "optscan.h"
#include "pathconv.h"

namespace wbsh::identity_detail {

	static const int kUserId = 1000;
	static const int kGroupId = 1000;
	static const char kUnknown[] = "unknown";
	static const char kOperatingSystem[] = "Msys";

	enum LongOption { kAll = 256, kIgnore };

	static bool rejectOperands(const char* tool, const OptScanResult& scan) {
		if (scan.operands.empty()) return false;

		perr(tool, "extra operand '" + scan.operands[0] + "'");
		return true;
	}

	static int builtin_whoami(Executor& exec, const std::vector<std::string>& args) {
		if (rejectArguments("whoami", args)) return 1;

		std::fprintf(cmdOut(), "%s\n", currentUserName(exec).c_str());
		return 0;
	}

	static int builtin_logname(Executor& exec, const std::vector<std::string>& args) {
		if (rejectArguments("logname", args)) return 1;

		std::fprintf(cmdOut(), "%s\n", currentUserName(exec).c_str());
		return 0;
	}

	static bool findUser(Executor& exec, const char* tool, const std::string& text,
			std::string& name) {
		const std::string current = currentUserName(exec);
		const bool is_current = text == current || text == std::to_string(kUserId);
		name = is_current ? current : text;

		Account account;
		if (is_current || resolveAccount(text, account)) return true;

		perr(tool, "'" + text + "': no such user");
		return false;
	}

	static int builtin_groups(Executor& exec, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("groups", args, {}, scan)) return 1;
		if (scan.operands.empty()) std::fprintf(cmdOut(), "%s\n", currentUserName(exec).c_str());

		int status = 0;
		for (const std::string& user : scan.operands) {
			std::string name;
			if (!findUser(exec, "groups", user, name)) status = 1;
			else std::fprintf(cmdOut(), "%s : %s\n", user.c_str(), name.c_str());
		}

		return status;
	}

	struct IdOptions {
		/// 'u', 'g', 'G', or 0 for the full line.
		int field = 0;
		bool as_name = false;
		char terminator = '\n';
		std::vector<std::string> users;
	};

	static const std::vector<OptDef> kIdOptions = {
		{ 'a', 'a', nullptr,  OptArg::None },
		{ 'g', 'g', "group",  OptArg::None },
		{ 'G', 'G', "groups", OptArg::None },
		{ 'n', 'n', "name",   OptArg::None },
		{ 'r', 'r', "real",   OptArg::None },
		{ 'u', 'u', "user",   OptArg::None },
		{ 'z', 'z', "zero",   OptArg::None },
	};

	static bool parseIdArgs(const std::vector<std::string>& args, IdOptions& options) {
		OptScanResult scan;
		if (!scanOptions("id", args, kIdOptions, scan)) return false;

		for (const int field : { 'u', 'g', 'G' }) {
			if (!scan.has(field)) continue;
			if (options.field != 0) {
				perr("id", "cannot print \"only\" of more than one choice");
				return false;
			}

			options.field = field;
		}

		options.as_name = scan.has('n');
		if (options.field == 0 && (options.as_name || scan.has('r'))) {
			perr("id", "cannot print only names or real IDs in default format");
			return false;
		}

		if (options.field == 0 && scan.has('z')) {
			perr("id", "option --zero not permitted in default format");
			return false;
		}

		if (scan.has('z')) options.terminator = '\0';
		options.users = std::move(scan.operands);
		return true;
	}

	static void printIdentity(const IdOptions& options, const std::string& user) {
		const char* const name = user.c_str();
		if (options.field == 0) {
			std::fprintf(cmdOut(), "uid=%d(%s) gid=%d(%s) groups=%d(%s)\n", kUserId, name, kGroupId,
				name,
				kGroupId, name);
			return;
		}

		const int id = options.field == 'u' ? kUserId : kGroupId;
		const std::string shown = options.as_name ? user : std::to_string(id);
		std::fprintf(cmdOut(), "%s%c", shown.c_str(), options.terminator);
	}

	static int builtin_id(Executor& exec, const std::vector<std::string>& args) {
		IdOptions options;
		if (!parseIdArgs(args, options)) return 1;
		if (options.users.empty()) printIdentity(options, currentUserName(exec));

		int status = 0;
		for (const std::string& user : options.users) {
			std::string name;
			if (findUser(exec, "id", user, name)) printIdentity(options, name);
			else                                  status = 1;
		}

		return status;
	}

	static std::string computerName(COMPUTER_NAME_FORMAT format) {
		DWORD length = 0;
		::GetComputerNameExW(format, nullptr, &length);
		std::wstring name(length, L'\0');
		if (length == 0 || ::GetComputerNameExW(format, name.data(), &length) == 0) return {};

		name.resize(length);
		return wideToUtf8(name);
	}

	static std::string shellHostName(Executor& exec) {
		std::string host = exec.env().get("HOSTNAME");
		if (host.empty()) host = exec.env().get("COMPUTERNAME");
		if (host.empty()) host = computerName(ComputerNameNetBIOS);
		return host;
	}

	static const std::vector<OptDef> kHostnameOptions = {
		{ 'd', 'd', "domain", OptArg::None },
		{ 'f', 'f', "fqdn",   OptArg::None },
		{ 'f', 0,   "long",   OptArg::None },
		{ 's', 's', "short",  OptArg::None },
	};

	static int builtin_hostname(Executor& exec, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("hostname", args, kHostnameOptions, scan)) return 1;
		if (!scan.operands.empty()) {
			perr("hostname", "the name of the computer cannot be set here");
			return 1;
		}

		std::string host = shellHostName(exec);
		if (scan.has('s')) host = host.substr(0, host.find('.'));
		if (scan.has('f')) host = computerName(ComputerNameDnsFullyQualified);
		if (scan.has('d')) host = computerName(ComputerNameDnsDomain);
		std::fprintf(cmdOut(), "%s\n", host.c_str());
		return 0;
	}

	static const std::vector<OptDef> kUnameOptions = {
		{ 'a', 'a', "all",               OptArg::None },
		{ 's', 's', "kernel-name",       OptArg::None },
		{ 's', 0,   "sysname",           OptArg::None },
		{ 'n', 'n', "nodename",          OptArg::None },
		{ 'r', 'r', "kernel-release",    OptArg::None },
		{ 'r', 0,   "release",           OptArg::None },
		{ 'v', 'v', "kernel-version",    OptArg::None },
		{ 'm', 'm', "machine",           OptArg::None },
		{ 'p', 'p', "processor",         OptArg::None },
		{ 'i', 'i', "hardware-platform", OptArg::None },
		{ 'o', 'o', "operating-system",  OptArg::None },
	};

	static std::string machineName() {
#if defined(_M_ARM64) || defined(__aarch64__)
		return "aarch64";
#else
		return "x86_64";
#endif
	}

	static std::string unameField(Executor& exec, int field) {
		const Environment& env = exec.env();
		const WindowsVersion os = windowsVersion();
		switch (field) {
			case 's':
				return unameSystemName(env.get("MSYSTEM"), env.get("WBSH_UNAME_S"));
			case 'n':
				return env.get(env.get("COMPUTERNAME").empty() ? "HOSTNAME" : "COMPUTERNAME");
			case 'r':
				return std::to_string(os.major) + "." + std::to_string(os.minor);
			case 'v':
				return std::to_string(os.build);
			case 'm':
				return machineName();
			case 'o':
				return kOperatingSystem;
			default:
				return kUnknown;
		}
	}

	static int builtin_uname(Executor& exec, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("uname", args, kUnameOptions, scan)) return 1;
		if (rejectOperands("uname", scan)) return 1;

		// -a leaves out -p and -i, whose answer is unknown, as GNU uname does.
		const std::string all = "snrvmo";
		std::string line;
		for (const char field : std::string("snrvmpio")) {
			const bool wanted = scan.hits.empty() ? field == 's'
				: scan.has(field) || (scan.has('a') && all.find(field) != std::string::npos);
			if (!wanted) continue;
			if (!line.empty()) line.push_back(' ');
			line += unameField(exec, field);
		}

		std::fprintf(cmdOut(), "%s\n", line.c_str());
		return 0;
	}

	static const std::vector<OptDef> kNprocOptions = {
		{ kAll,    0, "all",    OptArg::None },
		{ kIgnore, 0, "ignore", OptArg::Required },
	};

	static bool parseIgnored(const OptScanResult& scan, unsigned long& ignored) {
		for (const OptHit& hit : scan.hits) {
			std::size_t used = 0;
			if (hit.id != kIgnore) continue;

			const bool number = !hit.value.empty() && hit.value[0] != '-'
				&& parseUL(hit.value, ignored, 10, &used) && used == hit.value.size();
			if (number) continue;

			perr("nproc", "invalid number: '" + hit.value + "'");
			return false;
		}

		return true;
	}

	static int builtin_nproc(Executor&, const std::vector<std::string>& args) {
		OptScanResult scan;
		unsigned long ignored = 0;
		if (!scanOptions("nproc", args, kNprocOptions, scan)) return 1;
		if (rejectOperands("nproc", scan) || !parseIgnored(scan, ignored)) return 1;

		const unsigned long count = std::thread::hardware_concurrency();
		std::fprintf(cmdOut(), "%lu\n", count > ignored ? count - ignored : 1);
		return 0;
	}

}  // namespace wbsh::identity_detail

namespace wbsh {

	void registerIdentityBuiltins(Executor& exec) {
		exec.registerBuiltin("whoami",   identity_detail::builtin_whoami);
		exec.registerBuiltin("logname",  identity_detail::builtin_logname);
		exec.registerBuiltin("id",       identity_detail::builtin_id);
		exec.registerBuiltin("groups",   identity_detail::builtin_groups);
		exec.registerBuiltin("hostname", identity_detail::builtin_hostname);
		exec.registerBuiltin("uname",    identity_detail::builtin_uname);
		exec.registerBuiltin("nproc",    identity_detail::builtin_nproc);
	}

}  // namespace wbsh
