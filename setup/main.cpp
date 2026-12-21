// CIDE Dev Setup: sets up everything needed to build CIDEditor from source.
// Plain C++ / Win32 / Dear ImGui (DirectX 11) - nothing from the toolchain it installs.
// Build: setup\build.bat in the CIDEditor-SDK repo

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <urlmon.h>
#include <bcrypt.h>
#include <d3d11.h>
#include <dwmapi.h>

#include <atomic>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "imgui/imgui.h"
#include "imgui/imgui_impl_dx11.h"
#include "imgui/imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static const char* REPO_URL = "https://github.com/C-I-D-E-LABS/CIDEditor-Source.git";
static const char* SDK_URL = "https://github.com/C-I-D-E-LABS/CIDEditor-SDK/releases/latest/download/cide-sdk-windows.zip";
static const wchar_t* VS_URL = L"https://aka.ms/vs/17/release/vs_BuildTools.exe";
static const wchar_t* GIT_URL = L"https://github.com/git-for-windows/git/releases/download/v2.47.1.windows.1/PortableGit-2.47.1-64-bit.7z.exe";

// ---------------------------------------------------------------- text

static std::wstring W(const std::string& s) {
	if (s.empty()) return L"";
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring w(n, 0);
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
	return w;
}

static std::string U(const std::wstring& w) {
	if (w.empty()) return "";
	int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, 0);
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
	return s;
}

static std::string trim(std::string s) {
	size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
	return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static std::wstring quote(const std::wstring& path) { return L"\"" + path + L"\""; }

static bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

static bool isDir(const std::wstring& path) {
	DWORD a = GetFileAttributesW(path.c_str());
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring envVar(const wchar_t* name) {
	wchar_t buf[32768];
	DWORD n = GetEnvironmentVariableW(name, buf, 32768);
	return n ? std::wstring(buf, n) : L"";
}

static std::string readFile(const std::wstring& path) {
	FILE* f = _wfopen(path.c_str(), L"rb");
	if (!f) return "";
	std::string s;
	char buf[65536];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
	fclose(f);
	return s;
}

static bool writeFile(const std::wstring& path, const std::string& text) {
	FILE* f = _wfopen(path.c_str(), L"wb");
	if (!f) return false;
	fwrite(text.data(), 1, text.size(), f);
	fclose(f);
	return true;
}

static void makeDirs(const std::wstring& path) {
	for (size_t i = 3; i <= path.size(); i++)
		if (i == path.size() || path[i] == L'\\') CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
}

// value of "key": "value" in a small JSON file
static std::string jsonString(const std::string& json, const std::string& key) {
	size_t k = json.find("\"" + key + "\"");
	if (k == std::string::npos) return "";
	size_t a = json.find('"', json.find(':', k) + 1), b = json.find('"', a + 1);
	return a == std::string::npos || b == std::string::npos ? "" : json.substr(a + 1, b - a - 1);
}

// ---------------------------------------------------------------- log and steps

static std::mutex logLock;
static std::vector<std::string> logLines;

static void say(const std::string& line) {
	std::lock_guard<std::mutex> g(logLock);
	logLines.push_back(line);
	if (logLines.size() > 5000) logLines.erase(logLines.begin(), logLines.begin() + 1000);
}

enum class State { Waiting, Running, Done, Skipped, Failed };

struct Step {
	std::string title;
	std::atomic<State> state{State::Waiting};
	std::atomic<float> progress{-1};
	std::function<void(Step&)> run;
	std::mutex lock;
	std::string noteText;

	void note(const std::string& n) {
		std::lock_guard<std::mutex> g(lock);
		noteText = n;
	}
	std::string note() {
		std::lock_guard<std::mutex> g(lock);
		return noteText;
	}
};

struct Failure {
	std::string why;
};

[[noreturn]] static void fail(const std::string& why) { throw Failure{why}; }

// ---------------------------------------------------------------- processes

static HANDLE job = nullptr;

// everything this program starts goes in a job, so closing the window stops it all
static void makeJob() {
	job = CreateJobObjectW(nullptr, nullptr);
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {};
	info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
	SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof info);
	AssignProcessToJobObject(job, GetCurrentProcess());
}

// runs a command line through cmd.exe, handing each output line to onLine (or the log); returns the exit code
static int run(const std::wstring& command, const std::wstring& dir = L"", std::function<void(const std::string&)> onLine = nullptr) {
	SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
	HANDLE readEnd, writeEnd;
	if (!CreatePipe(&readEnd, &writeEnd, &sa, 0)) return -1;
	SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);

	STARTUPINFOW si = {sizeof si};
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = si.hStdError = writeEnd;
	si.hStdInput = nullptr;
	PROCESS_INFORMATION pi = {};
	std::wstring line = L"cmd.exe /d /s /c \"" + command + L"\"";
	BOOL ok = CreateProcessW(nullptr, &line[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi);
	CloseHandle(writeEnd);
	if (!ok) {
		CloseHandle(readEnd);
		return -1;
	}

	std::string pending;
	char buf[4096];
	DWORD n;
	auto emit = [&](std::string s) {
		if (onLine) onLine(s);
		else if (!trim(s).empty()) say(s);
	};
	while (ReadFile(readEnd, buf, sizeof buf, &n, nullptr) && n > 0) {
		pending.append(buf, n);
		size_t at;
		while ((at = pending.find_first_of("\r\n")) != std::string::npos) {
			std::string l = pending.substr(0, at);
			pending.erase(0, at + 1);
			if (!l.empty()) emit(l);
		}
	}
	if (!pending.empty()) emit(pending);
	CloseHandle(readEnd);
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 0;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	return (int)code;
}

static std::string firstLine(const std::wstring& command) {
	std::string found;
	run(command, L"", [&](const std::string& l) {
		if (found.empty() && !trim(l).empty()) found = trim(l);
	});
	return found;
}

// starts a program the Windows shell way (it may ask for admin rights) and waits for it
static int runElevatable(const std::wstring& exe, const std::wstring& args) {
	SHELLEXECUTEINFOW info = {sizeof info};
	info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
	info.lpFile = exe.c_str();
	info.lpParameters = args.c_str();
	info.nShow = SW_SHOWNORMAL;
	if (!ShellExecuteExW(&info) || !info.hProcess) return -1;
	WaitForSingleObject(info.hProcess, INFINITE);
	DWORD code = 0;
	GetExitCodeProcess(info.hProcess, &code);
	CloseHandle(info.hProcess);
	return (int)code;
}

// ---------------------------------------------------------------- downloads and checksums

class Progress : public IBindStatusCallback {
public:
	std::atomic<float>* out;
	explicit Progress(std::atomic<float>* out) : out(out) {}
	HRESULT STDMETHODCALLTYPE OnProgress(ULONG done, ULONG total, ULONG, LPCWSTR) override {
		*out = total > 0 ? (float)done / (float)total : -1.0f;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE OnStartBinding(DWORD, IBinding*) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE GetPriority(LONG*) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE OnLowResource(DWORD) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnStopBinding(HRESULT, LPCWSTR) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE GetBindInfo(DWORD*, BINDINFO*) override { return E_NOTIMPL; }
	HRESULT STDMETHODCALLTYPE OnDataAvailable(DWORD, DWORD, FORMATETC*, STGMEDIUM*) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE OnObjectAvailable(REFIID, IUnknown*) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** p) override {
		if (id == IID_IUnknown || id == IID_IBindStatusCallback) {
			*p = this;
			return S_OK;
		}
		*p = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
	ULONG STDMETHODCALLTYPE Release() override { return 1; }
};

static void download(const std::wstring& url, const std::wstring& file, std::atomic<float>& progress) {
	makeDirs(file.substr(0, file.find_last_of(L'\\')));
	std::wstring part = file + L".part";
	DeleteFileW(part.c_str());
	Progress cb(&progress);
	HRESULT hr = URLDownloadToFileW(nullptr, url.c_str(), part.c_str(), 0, &cb);
	if (FAILED(hr)) {
		char code[16];
		snprintf(code, sizeof code, "%08lX", (unsigned long)hr);
		fail("Download failed (" + U(url) + "): error 0x" + code);
	}
	DeleteFileW(file.c_str());
	MoveFileW(part.c_str(), file.c_str());
	progress = 1;
}

static std::string sha256(const std::string& data) {
	BCRYPT_ALG_HANDLE alg;
	BCRYPT_HASH_HANDLE hash;
	unsigned char out[32];
	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
	BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
	BCryptHashData(hash, (PUCHAR)data.data(), (ULONG)data.size(), 0);
	BCryptFinishHash(hash, out, 32, 0);
	BCryptDestroyHash(hash);
	BCryptCloseAlgorithmProvider(alg, 0);
	std::string hex;
	char b[3];
	for (unsigned char c : out) {
		snprintf(b, 3, "%02x", c);
		hex += b;
	}
	return hex;
}

static std::string sha256File(const std::wstring& path) {
	FILE* f = _wfopen(path.c_str(), L"rb");
	if (!f) return "";
	BCRYPT_ALG_HANDLE alg;
	BCRYPT_HASH_HANDLE hash;
	unsigned char out[32];
	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
	BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
	std::vector<char> buf(1 << 20);
	size_t n;
	while ((n = fread(buf.data(), 1, buf.size(), f)) > 0) BCryptHashData(hash, (PUCHAR)buf.data(), (ULONG)n, 0);
	fclose(f);
	BCryptFinishHash(hash, out, 32, 0);
	BCryptDestroyHash(hash);
	BCryptCloseAlgorithmProvider(alg, 0);
	std::string hex;
	char b[3];
	for (unsigned char c : out) {
		snprintf(b, 3, "%02x", c);
		hex += b;
	}
	return hex;
}

static void removeFolder(const std::wstring& path) {
	if (exists(path)) run(L"rmdir /s /q " + quote(path));
}

// ---------------------------------------------------------------- what's on this computer

static bool vsInstalled() {
	std::wstring vswhere = envVar(L"ProgramFiles(x86)") + L"\\Microsoft Visual Studio\\Installer\\vswhere.exe";
	if (!exists(vswhere)) return false;
	std::string path = firstLine(quote(vswhere) + L" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath");
	return !path.empty() && exists(W(path));
}

static std::wstring systemGit() {
	std::string line = firstLine(L"where git");
	return line.size() > 7 && _stricmp(line.c_str() + line.size() - 7, "git.exe") == 0 ? W(line) : L"";
}

static bool isCheckout(const std::wstring& folder) {
	return exists(folder + L"\\project.xml") && exists(folder + L"\\.git") && exists(folder + L"\\building\\libs.xml");
}

static std::string folderProblem(const std::wstring& folder) {
	if (folder.empty()) return "Pick a folder.";
	if (folder.size() < 3 || folder[1] != L':') return "Use a full path, like C:\\CIDE\\CIDEditor-Source.";
	if (!exists(folder) || isCheckout(folder)) return "";
	if (!isDir(folder)) return "That's a file, not a folder.";
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
	bool empty = true;
	if (h != INVALID_HANDLE_VALUE) {
		do {
			std::wstring n = fd.cFileName;
			if (n != L"." && n != L".." && n != L".sdk") empty = false;
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}
	return empty ? "" : "That folder has other files in it. Pick an empty one, or an existing CIDEditor source folder.";
}

// ---------------------------------------------------------------- the setup itself

struct Setup {
	std::wstring folder, sdkDir;
	std::string repo = REPO_URL, sdk = SDK_URL, branch = "main";
	bool addToPath = true, buildAfter = true;
	std::vector<Step*> steps;
	std::atomic<bool> running{false}, finished{false}, failed{false};
	std::wstring git = L"git";

	void skip(Step& s, const std::string& why) {
		s.state = State::Skipped;
		s.note(why);
		say(why);
	}

	void visualStudio(Step& s) {
		if (vsInstalled()) return skip(s, "Already installed.");
		std::wstring file = envVar(L"TEMP") + L"\\cide-devsetup\\vs_BuildTools.exe";
		s.note("Downloading Microsoft's installer");
		download(VS_URL, file, s.progress);
		s.note("Installing - Windows will ask for permission");
		s.progress = -1;
		int code = runElevatable(file, L"--passive --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended");
		if (code != 0 && code != 3010) fail("The Visual Studio installer stopped (code " + std::to_string(code) + ").");
		if (!vsInstalled()) fail("Visual Studio's C++ tools still aren't there after installing.");
		s.note(code == 3010 ? "Installed (restart Windows when you can)" : "Installed");
	}

	void getGit(Step& s) {
		std::wstring local = sdkDir + L"\\git\\cmd\\git.exe";
		if (exists(local)) {
			git = local;
			return skip(s, "Using the one in .sdk.");
		}
		std::wstring found = systemGit();
		if (!found.empty()) {
			git = found;
			return skip(s, "Already installed.");
		}
		std::wstring file = envVar(L"TEMP") + L"\\cide-devsetup\\PortableGit.7z.exe";
		s.note("Downloading");
		download(GIT_URL, file, s.progress);
		s.note("Unpacking");
		s.progress = -1;
		makeDirs(sdkDir + L"\\git");
		if (run(quote(file) + L" -o" + quote(sdkDir + L"\\git") + L" -y") != 0 || !exists(local)) fail("Git couldn't be unpacked.");
		git = local;
		s.note("Installed in .sdk");
	}

	void source(Step& s) {
		if (isCheckout(folder)) return skip(s, "Already there.");
		makeDirs(folder);
		std::wstring g = quote(git), b = W(branch);
		s.note("Downloading (a browser window may ask you to sign in to GitHub)");
		if (!exists(folder + L"\\.git") && run(g + L" init -q", folder) != 0) fail("git init failed.");
		run(g + L" remote remove origin", folder);
		if (run(g + L" remote add origin \"" + W(repo) + L"\"", folder) != 0) fail("Couldn't set the repository address.");
		int code = run(g + L" fetch --progress origin " + b, folder, [&](const std::string& l) {
			size_t at = l.find("Receiving objects:");
			if (at != std::string::npos) {
				s.progress = (float)atoi(l.c_str() + at + 18) / 100.0f;
				return;
			}
			if (l.find('%') == std::string::npos && !trim(l).empty()) say(l);
		});
		if (code != 0) fail("Couldn't download the source. Check you have access to the repository.");
		if (run(g + L" checkout -q -B " + b + L" origin/" + b, folder) != 0) fail("Couldn't check out the source.");
		s.note("Downloaded");
	}

	void libraries(Step& s) {
		std::wstring zip = W(trim(sdk));
		if (zip.rfind(L"http://", 0) == 0 || zip.rfind(L"https://", 0) == 0) {
			std::wstring file = sdkDir + L"\\download\\cide-sdk-windows.zip";
			s.note("Downloading the frozen libraries");
			download(zip, file, s.progress);
			std::atomic<float> ignore{0};
			std::string expected;
			try {
				download(zip + L".sha256", file + L".sha256", ignore);
				expected = trim(readFile(file + L".sha256")).substr(0, 64);
			} catch (Failure&) {
			}
			if (!expected.empty()) {
				s.note("Checking the download");
				s.progress = -1;
				if (sha256File(file) != expected) fail("The download is damaged (its checksum doesn't match) - try again.");
			}
			zip = file;
		}
		if (!exists(zip)) fail("No libraries bundle at " + U(zip));

		s.note("Unpacking");
		s.progress = -1;
		std::wstring unpack = sdkDir + L"\\unpack";
		removeFolder(unpack);
		makeDirs(unpack);
		if (run(envVar(L"SystemRoot") + L"\\System32\\tar.exe -xf " + quote(zip) + L" -C " + quote(unpack)) != 0) fail("Couldn't unpack the bundle.");
		if (!exists(unpack + L"\\.haxelib") || !exists(unpack + L"\\haxe\\haxe.exe")) fail("That zip isn't a CIDEditor libraries bundle.");

		s.note("Putting it in place");
		for (const wchar_t* name : {L"haxe", L"neko"}) {
			removeFolder(sdkDir + L"\\" + name);
			if (!MoveFileW((unpack + L"\\" + name).c_str(), (sdkDir + L"\\" + name).c_str())) fail("Couldn't move " + U(name) + " into .sdk.");
		}
		std::wstring libs = folder + L"\\.haxelib";
		if (exists(libs)) {
			SYSTEMTIME t;
			GetLocalTime(&t);
			wchar_t stamp[32];
			swprintf(stamp, 32, L"-old-%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
			MoveFileW(libs.c_str(), (libs + stamp).c_str());
			say("Your old .haxelib is kept as .haxelib" + U(stamp));
		}
		if (!MoveFileW((unpack + L"\\.haxelib").c_str(), libs.c_str())) fail("Couldn't move the libraries into place.");
		CopyFileW((unpack + L"\\sdk.json").c_str(), (sdkDir + L"\\sdk.json").c_str(), FALSE);
		removeFolder(unpack);

		// the bundle matches libs.xml: mark setup as done so "cide setup" doesn't download them all again
		std::string info = readFile(sdkDir + L"\\sdk.json");
		std::wstring libsXml = folder + L"\\building\\libs.xml";
		if (exists(libsXml)) {
			std::string sum = sha256(readFile(libsXml));
			if (sum == jsonString(info, "libsXmlSha256")) writeFile(libsXml + L".sum", sum);
			else say("building/libs.xml changed since this bundle was made - run \"cide setup\" to update the libraries.");
		}
		s.note("Haxe " + jsonString(info, "haxe") + ", Neko " + jsonString(info, "neko") + " and the libraries");
	}

	void command(Step& s) {
		std::wstring bin = sdkDir + L"\\bin";
		makeDirs(bin);
		std::string f = U(folder);
		writeFile(bin + L"\\cide.bat",
			"@echo off\r\n"
			"setlocal\r\n"
			"set \"CIDE_ROOT=" + f + "\"\r\n"
			"set \"HAXEPATH=%CIDE_ROOT%\\.sdk\\haxe\"\r\n"
			"set \"NEKOPATH=%CIDE_ROOT%\\.sdk\\neko\"\r\n"
			"set \"PATH=%HAXEPATH%;%NEKOPATH%;%PATH%\"\r\n"
			"if exist \"%CIDE_ROOT%\\.sdk\\git\\cmd\\git.exe\" set \"PATH=%CIDE_ROOT%\\.sdk\\git\\cmd;%PATH%\"\r\n"
			"pushd \"%CIDE_ROOT%\"\r\n"
			"haxe -cp commandline -D analyzer-optimize --run Main %*\r\n"
			"set CIDE_EXIT=%ERRORLEVEL%\r\n"
			"popd\r\n"
			"exit /b %CIDE_EXIT%\r\n");
		if (!addToPath) return s.note("Made .sdk\\bin\\cide.bat (not added to PATH)");

		HKEY key;
		if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_READ | KEY_WRITE, &key) != ERROR_SUCCESS) fail("Couldn't open your PATH setting.");
		std::wstring path;
		DWORD type = REG_EXPAND_SZ, size = 0;
		if (RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size) == ERROR_SUCCESS && size > 0) {
			path.resize(size / sizeof(wchar_t));
			RegQueryValueExW(key, L"Path", nullptr, &type, (LPBYTE)&path[0], &size);
			while (!path.empty() && path.back() == 0) path.pop_back();
		}
		bool there = false;
		size_t start = 0;
		while (start <= path.size()) {
			size_t end = path.find(L';', start);
			if (end == std::wstring::npos) end = path.size();
			if (_wcsicmp(path.substr(start, end - start).c_str(), bin.c_str()) == 0) there = true;
			start = end + 1;
		}
		if (!there) {
			if (!path.empty() && path.back() != L';') path += L';';
			path += bin;
			DWORD t = type == REG_SZ ? REG_SZ : REG_EXPAND_SZ;
			RegSetValueExW(key, L"Path", 0, t, (const BYTE*)path.c_str(), (DWORD)((path.size() + 1) * sizeof(wchar_t)));
			SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG, 3000, nullptr);
		}
		RegCloseKey(key);
		s.note("Added - open a new terminal and type: cide help");
	}

	// the build gets its own terminal window, outside the job, so it carries on if this one closes
	void build(Step& s) {
		std::wstring cmd = L"cmd.exe /k \"title CIDEditor first build & " + quote(sdkDir + L"\\bin\\cide.bat") + L" build editor\"";
		STARTUPINFOW si = {sizeof si};
		PROCESS_INFORMATION pi = {};
		if (!CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_BREAKAWAY_FROM_JOB, nullptr, folder.c_str(), &si, &pi))
			fail("Couldn't open a terminal for the build.");
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
		s.note("Running in its own terminal window");
	}

	void add(const char* title, void (Setup::*fn)(Step&)) {
		Step* s = new Step();
		s->title = title;
		s->run = [this, fn](Step& st) { (this->*fn)(st); };
		steps.push_back(s);
	}

	void start() {
		sdkDir = folder + L"\\.sdk";
		if (steps.empty()) {
			add("Visual Studio C++ build tools", &Setup::visualStudio);
			add("Git", &Setup::getGit);
			add("CIDEditor source", &Setup::source);
			add("Haxe, Neko and libraries", &Setup::libraries);
			add("cide command", &Setup::command);
			if (buildAfter) add("First build", &Setup::build);
		}
		running = true;
		finished = failed = false;
		std::thread([this]() {
			CoInitializeEx(nullptr, COINIT_MULTITHREADED);
			for (Step* s : steps) {
				if (s->state == State::Done || s->state == State::Skipped) continue;
				s->state = State::Running;
				s->note("");
				say("== " + s->title);
				try {
					s->run(*s);
					if (s->state == State::Running) s->state = State::Done;
				} catch (Failure& f) {
					s->state = State::Failed;
					s->note(f.why);
					say("!! " + f.why);
					failed = true;
					break;
				} catch (...) {
					s->state = State::Failed;
					s->note("Something went wrong.");
					failed = true;
					break;
				}
			}
			running = false;
			finished = true;
			say(failed ? "Setup stopped." : "All done.");
			CoUninitialize();
		}).detach();
	}
};

// ---------------------------------------------------------------- the window

static const ImU32 ACCENT = IM_COL32(0xE4, 0x63, 0x36, 0xFF);
static const ImU32 TEXT_DIM = IM_COL32(0xA2, 0xA5, 0xAA, 0xFF);
static const ImU32 GOOD = IM_COL32(0x8F, 0xD1, 0x8F, 0xFF);
static const ImU32 BAD = IM_COL32(0xF0, 0x7A, 0x7A, 0xFF);

static ImVec4 rgb(int argb) {
	return ImVec4(((argb >> 16) & 0xFF) / 255.f, ((argb >> 8) & 0xFF) / 255.f, (argb & 0xFF) / 255.f, ((unsigned)argb >> 24) / 255.f);
}

// CIDEditor's look (libs/cide/src/cide/imgui/EditorTheme.hx)
static void theme(float scale) {
	ImGuiStyle& s = ImGui::GetStyle();
	s.WindowRounding = 0;
	s.ChildRounding = s.PopupRounding = s.FrameRounding = s.GrabRounding = s.ScrollbarRounding = 2;
	s.WindowBorderSize = 0;
	s.ChildBorderSize = s.PopupBorderSize = 1;
	s.FramePadding = ImVec2(6, 4);
	s.ItemSpacing = ImVec2(6, 5);
	s.ScrollbarSize = 10;
	ImVec4* c = s.Colors;
	c[ImGuiCol_Text] = rgb(0xFFE4E5E7);
	c[ImGuiCol_TextDisabled] = rgb(0xFFA2A5AA);
	c[ImGuiCol_WindowBg] = rgb(0xFF1F1C1E);
	c[ImGuiCol_ChildBg] = rgb(0xFF191617);
	c[ImGuiCol_PopupBg] = rgb(0xFF2A272A);
	c[ImGuiCol_Border] = rgb(0xFF333033);
	c[ImGuiCol_FrameBg] = rgb(0xFF2F2C2F);
	c[ImGuiCol_FrameBgHovered] = rgb(0xFF373438);
	c[ImGuiCol_FrameBgActive] = rgb(0xFF3F3D41);
	c[ImGuiCol_Button] = rgb(0xFF2F2C2F);
	c[ImGuiCol_ButtonHovered] = rgb(0xFF373438);
	c[ImGuiCol_ButtonActive] = rgb(0xFF3F3D41);
	c[ImGuiCol_Header] = rgb(0x40E46336);
	c[ImGuiCol_HeaderHovered] = rgb(0x0FFFFFFF);
	c[ImGuiCol_HeaderActive] = rgb(0x60E46336);
	c[ImGuiCol_Separator] = rgb(0xFF333033);
	c[ImGuiCol_CheckMark] = rgb(0xFFE46336);
	c[ImGuiCol_PlotHistogram] = rgb(0xFFE46336);
	c[ImGuiCol_ScrollbarBg] = rgb(0x00000000);
	c[ImGuiCol_ScrollbarGrab] = rgb(0xFF35363A);
	c[ImGuiCol_ScrollbarGrabHovered] = rgb(0xFF404145);
	c[ImGuiCol_ScrollbarGrabActive] = rgb(0xFF4C4D52);
	c[ImGuiCol_TextSelectedBg] = rgb(0x55E46336);
	s.ScaleAllSizes(scale);
}

static bool bigButton(const char* label, bool primary, float width) {
	if (primary) {
		ImGui::PushStyleColor(ImGuiCol_Button, rgb(0xFFE46336));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0xFFE6773F));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0xFFC2542E));
		ImGui::PushStyleColor(ImGuiCol_Text, rgb(0xFF220E08));
	}
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * ImGui::GetFontSize() / 17, 6 * ImGui::GetFontSize() / 17));
	bool clicked = ImGui::Button(label, ImVec2(width, 0));
	ImGui::PopStyleVar();
	if (primary) ImGui::PopStyleColor(4);
	return clicked;
}

static void label(const char* text) { ImGui::TextColored(rgb(0xFFA2A5AA), "%s", text); }

struct App {
	int page = 0;
	Setup setup;
	char folder[1024] = {}, repo[1024] = {}, sdk[2048] = {};
	bool addToPath = true, buildAfter = true, followLog = true, autoStart = false;
	std::atomic<bool> checked{false};
	std::atomic<int> vsFound{-1};
	std::wstring gitFound;
	std::mutex gitLock;
	std::string problem;
	HWND window = nullptr;

	void init(int argc, wchar_t** argv) {
		std::wstring docs = envVar(L"USERPROFILE");
		std::wstring def = (docs.empty() ? L"C:\\CIDE" : docs + L"\\Documents") + L"\\CIDEditor-Source";
		strcpy_s(folder, U(def).c_str());
		strcpy_s(repo, REPO_URL);
		strcpy_s(sdk, SDK_URL);
		wchar_t cwd[MAX_PATH];
		GetCurrentDirectoryW(MAX_PATH, cwd);
		if (isCheckout(cwd)) strcpy_s(folder, U(cwd).c_str());
		wchar_t exe[MAX_PATH];
		GetModuleFileNameW(nullptr, exe, MAX_PATH);
		std::wstring beside = std::wstring(exe).substr(0, std::wstring(exe).find_last_of(L'\\')) + L"\\cide-sdk-windows.zip";
		if (exists(beside)) strcpy_s(sdk, U(beside).c_str());
		for (int i = 1; i < argc; i++) {
			std::wstring a = argv[i];
			std::string next = i + 1 < argc ? U(argv[i + 1]) : "";
			if (a == L"--folder") strcpy_s(folder, next.c_str()), i++;
			else if (a == L"--repo") strcpy_s(repo, next.c_str()), i++;
			else if (a == L"--sdk") strcpy_s(sdk, next.c_str()), i++;
			else if (a == L"--no-build") buildAfter = false;
			else if (a == L"--no-path") addToPath = false;
			else if (a == L"--auto") autoStart = true;
		}
		std::thread([this]() {
			vsFound = vsInstalled() ? 1 : 0;
			std::wstring g = systemGit();
			{
				std::lock_guard<std::mutex> l(gitLock);
				gitFound = g;
			}
			checked = true;
		}).detach();
	}

	void browse() {
		IFileOpenDialog* dialog = nullptr;
		if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
		DWORD options;
		dialog->GetOptions(&options);
		dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
		dialog->SetTitle(L"Where should the CIDEditor source go?");
		if (SUCCEEDED(dialog->Show(window))) {
			IShellItem* item;
			if (SUCCEEDED(dialog->GetResult(&item))) {
				PWSTR path;
				if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
					strcpy_s(folder, U(path).c_str());
					CoTaskMemFree(path);
					problem.clear();
				}
				item->Release();
			}
		}
		dialog->Release();
	}

	void row(const char* name, const std::string& status, bool ok) {
		float s = ImGui::GetFontSize() / 17;
		ImGui::TextUnformatted(name);
		ImGui::SameLine(300 * s);
		ImGui::TextColored(rgb(ok ? 0xFF8FD18F : 0xFFA2A5AA), "%s", status.c_str());
	}

	void choose(float s) {
		label("SOURCE FOLDER");
		ImGui::SetNextItemWidth(-90 * s);
		if (ImGui::InputText("##folder", folder, sizeof folder)) problem.clear();
		ImGui::SameLine();
		if (ImGui::Button("Browse...", ImVec2(-1, 0))) browse();
		bool existing = isCheckout(W(folder));
		ImGui::TextColored(rgb(0xFFA2A5AA), "%s", existing ? "Already has the source - setup fills in what's missing." : "The source gets downloaded here.");
		ImGui::Dummy(ImVec2(0, 10 * s));

		label("WILL SET UP");
		int vs = vsFound;
		std::wstring g;
		{
			std::lock_guard<std::mutex> l(gitLock);
			g = gitFound;
		}
		row("Visual Studio C++ build tools", vs < 0 ? "Checking..." : (vs ? "Installed" : "Will be installed (about 2 GB from Microsoft)"), vs == 1);
		row("Git", !checked ? "Checking..." : (!g.empty() ? "Installed" : "Portable Git goes in .sdk"), !g.empty());
		row("CIDEditor source", existing ? "Already there" : "Downloaded from GitHub", existing);
		row("Haxe 4.3.7, Neko and every library", "Frozen bundle, same versions as the main build", false);
		row("cide command", addToPath ? "Added to your PATH" : "In .sdk\\bin", false);
		ImGui::Dummy(ImVec2(0, 6 * s));
		ImGui::Checkbox("Add the cide command to PATH", &addToPath);
		ImGui::Checkbox("Start the first build when it's done (opens a terminal, takes a while)", &buildAfter);
		ImGui::Dummy(ImVec2(0, 6 * s));
		if (ImGui::TreeNode("Advanced")) {
			label("REPOSITORY");
			ImGui::SetNextItemWidth(-1);
			ImGui::InputText("##repo", repo, sizeof repo);
			label("LIBRARIES BUNDLE (A LINK, OR A .ZIP ON THIS COMPUTER)");
			ImGui::SetNextItemWidth(-1);
			ImGui::InputText("##sdk", sdk, sizeof sdk);
			ImGui::TreePop();
		}

		float left = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeight() - 34 * s;
		if (left > 0) ImGui::Dummy(ImVec2(0, left));
		if (!problem.empty()) ImGui::TextColored(rgb(0xFFF07A7A), "%s", problem.c_str());
		else ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
		ImGui::BeginDisabled(!checked);
		if (bigButton("Install", true, 140 * s)) start();
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (bigButton("Cancel", false, 100 * s)) PostMessageW(window, WM_CLOSE, 0, 0);
	}

	void start() {
		std::wstring path = W(trim(folder));
		for (auto& c : path)
			if (c == L'/') c = L'\\';
		while (path.size() > 3 && path.back() == L'\\') path.pop_back();
		problem = folderProblem(path);
		if (!problem.empty()) return;
		setup.folder = path;
		setup.repo = trim(repo);
		setup.sdk = trim(sdk);
		setup.addToPath = addToPath;
		setup.buildAfter = buildAfter;
		setup.start();
		page = 1;
	}

	void progress(float s) {
		static const char* spin[] = {"|", "/", "-", "\\"};
		for (Step* step : setup.steps) {
			State st = step->state;
			const char* mark = st == State::Running ? spin[(int)(ImGui::GetTime() * 8) % 4] : st == State::Done ? "OK" : st == State::Skipped ? "--" : st == State::Failed ? "!!" : "";
			ImU32 color = st == State::Done || st == State::Skipped ? GOOD : st == State::Failed ? BAD : st == State::Running ? ACCENT : TEXT_DIM;
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::TextUnformatted(mark);
			ImGui::PopStyleColor();
			ImGui::SameLine(36 * s);
			ImGui::TextUnformatted(step->title.c_str());
			std::string note = step->note();
			if (!note.empty()) {
				ImGui::SameLine(300 * s);
				ImGui::PushStyleColor(ImGuiCol_Text, st == State::Failed ? BAD : TEXT_DIM);
				ImGui::TextUnformatted(note.c_str());
				ImGui::PopStyleColor();
			}
			if (st == State::Running) {
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 30 * s);
				float p = step->progress;
				ImGui::ProgressBar(p < 0 ? -1.0f * (float)ImGui::GetTime() : p, ImVec2(-1, 6 * s), "");
			}
		}
		ImGui::Dummy(ImVec2(0, 8 * s));
		label("LOG");
		float footer = ImGui::GetFrameHeight() + 22 * s;
		if (ImGui::BeginChild("##log", ImVec2(0, -footer), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar)) {
			std::vector<std::string> lines;
			{
				std::lock_guard<std::mutex> g(logLock);
				lines = logLines;
			}
			ImGuiListClipper clip;
			clip.Begin((int)lines.size());
			while (clip.Step())
				for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
					const std::string& l = lines[i];
					bool head = l.rfind("== ", 0) == 0, err = l.rfind("!! ", 0) == 0;
					ImGui::PushStyleColor(ImGuiCol_Text, head ? ACCENT : err ? BAD : TEXT_DIM);
					ImGui::TextUnformatted(head || err ? l.c_str() + 3 : l.c_str());
					ImGui::PopStyleColor();
				}
			if (ImGui::GetScrollY() < ImGui::GetScrollMaxY() - 4) followLog = false;
			else followLog = true;
			if (followLog) ImGui::SetScrollHereY(1);
		}
		ImGui::EndChild();
		ImGui::Dummy(ImVec2(0, 6 * s));

		if (setup.finished) {
			if (setup.failed) {
				if (bigButton("Try again", true, 140 * s)) setup.start();
				ImGui::SameLine();
			} else {
				ImGui::TextColored(rgb(0xFF8FD18F), "%s", "Set up. In a new terminal in the source folder: cide build editor");
			}
			if (bigButton("Open folder", false, 140 * s)) ShellExecuteW(nullptr, L"open", setup.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
			ImGui::SameLine();
			if (bigButton("Close", false, 100 * s)) PostMessageW(window, WM_CLOSE, 0, 0);
		} else {
			ImGui::TextColored(rgb(0xFFA2A5AA), "%s", "Working - you can leave this running.");
		}
	}

	void draw() {
		float s = ImGui::GetFontSize() / 17;
		const ImGuiViewport* vp = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(vp->WorkPos);
		ImGui::SetNextWindowSize(vp->WorkSize);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(30 * s, 24 * s));
		ImGui::Begin("##devsetup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
		ImGui::PushStyleColor(ImGuiCol_Text, ACCENT);
		ImGui::TextUnformatted("CIDEditor Dev Setup");
		ImGui::PopStyleColor();
		ImGui::TextColored(rgb(0xFFA2A5AA), "%s", "Everything needed to build CIDEditor from source.");
		ImGui::Dummy(ImVec2(0, 6 * s));
		ImGui::Separator();
		ImGui::Dummy(ImVec2(0, 6 * s));
		if (page == 0) choose(s);
		else progress(s);
		ImGui::End();
		ImGui::PopStyleVar();
		if (autoStart && checked && page == 0) {
			autoStart = false;
			start();
		}
	}
};

// ---------------------------------------------------------------- DirectX 11 and the main loop

static ID3D11Device* device = nullptr;
static ID3D11DeviceContext* context = nullptr;
static IDXGISwapChain* swapChain = nullptr;
static ID3D11RenderTargetView* target = nullptr;
static UINT resizeW = 0, resizeH = 0;

static void makeTarget() {
	ID3D11Texture2D* back = nullptr;
	swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
	device->CreateRenderTargetView(back, nullptr, &target);
	back->Release();
}

static bool makeDevice(HWND hwnd) {
	DXGI_SWAP_CHAIN_DESC sd = {};
	sd.BufferCount = 2;
	sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = hwnd;
	sd.SampleDesc.Count = 1;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
	const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
	D3D_FEATURE_LEVEL got;
	HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &swapChain, &device, &got, &context);
	if (hr == DXGI_ERROR_UNSUPPORTED)
		hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &swapChain, &device, &got, &context);
	if (FAILED(hr)) return false;
	makeTarget();
	return true;
}

static LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
	if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
	switch (msg) {
		case WM_SIZE:
			if (wp != SIZE_MINIMIZED) {
				resizeW = LOWORD(lp);
				resizeH = HIWORD(lp);
			}
			return 0;
		case WM_SYSCOMMAND:
			if ((wp & 0xfff0) == SC_KEYMENU) return 0;
			break;
		case WM_DESTROY:
			PostQuitMessage(0);
			return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	makeJob();

	WNDCLASSEXW wc = {sizeof wc, CS_CLASSDC, wndProc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"CIDEDevSetup", nullptr};
	RegisterClassExW(&wc);
	float scale = GetDpiForSystem() / 96.0f;
	int w = (int)(900 * scale), h = (int)(640 * scale);
	HWND hwnd = CreateWindowW(wc.lpszClassName, L"CIDEditor Dev Setup", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
	BOOL dark = TRUE;
	DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
	if (!makeDevice(hwnd)) {
		MessageBoxW(nullptr, L"Couldn't start DirectX 11.", L"CIDEditor Dev Setup", MB_ICONERROR);
		return 1;
	}
	ShowWindow(hwnd, SW_SHOWDEFAULT);
	UpdateWindow(hwnd);

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	std::wstring windir = envVar(L"WINDIR");
	std::string font = U(windir + L"\\Fonts\\segoeui.ttf");
	if (exists(W(font))) io.Fonts->AddFontFromFileTTF(font.c_str(), 17 * scale);
	theme(scale);
	ImGui_ImplWin32_Init(hwnd);
	ImGui_ImplDX11_Init(device, context);

	App app;
	app.window = hwnd;
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	app.init(argc, argv);

	bool done = false;
	while (!done) {
		MSG msg;
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
			if (msg.message == WM_QUIT) done = true;
		}
		if (done) break;
		if (resizeW != 0 && resizeH != 0) {
			if (target) target->Release();
			swapChain->ResizeBuffers(0, resizeW, resizeH, DXGI_FORMAT_UNKNOWN, 0);
			resizeW = resizeH = 0;
			makeTarget();
		}
		ImGui_ImplDX11_NewFrame();
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();
		app.draw();
		ImGui::Render();
		const float clear[4] = {0.098f, 0.086f, 0.090f, 1};
		context->OMSetRenderTargets(1, &target, nullptr);
		context->ClearRenderTargetView(target, clear);
		ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
		swapChain->Present(1, 0);
	}

	ImGui_ImplDX11_Shutdown();
	ImGui_ImplWin32_Shutdown();
	ImGui::DestroyContext();
	if (target) target->Release();
	swapChain->Release();
	context->Release();
	device->Release();
	DestroyWindow(hwnd);
	CoUninitialize();
	return 0;
}
