/*
 * run-obs: development launcher, only built in OBS_STUDIO_DIR mode.
 *
 * Starts the local obs-studio build (the one the plugin was just copied into) in portable
 * mode, from its own bin\64bit folder, and waits for it to exit. It exists so Visual Studio's
 * CMake mode has an executable startup item: building it builds obs-studio and the plugin
 * first. Any arguments are passed on to obs64.exe.
 *
 * Debugging: Visual Studio's CMake mode always debugs the startup target itself (it ignores
 * launch.vs.json's "program"), which would leave OBS undebugged. So when a debugger is
 * attached to run-obs, it starts OBS and immediately asks the Visual Studio instance that
 * launched it (found in the Running Object Table as "!VisualStudio.DTE.*:<pid>") to attach
 * to OBS through DTE automation. OBS isn't started suspended: attaching before the process
 * has initialized makes Windows raise its initial loader breakpoint, which Visual Studio
 * then reports as "A breakpoint instruction (__debugbreak() ...) was executed". Attaching
 * takes well under a second and plugins load a few seconds after start, so breakpoints in
 * obs_module_load are still hit. OBS is also put in a kill-on-close
 * job, so stopping the debugger (which kills run-obs) closes OBS too. Without a debugger,
 * none of that happens.
 *
 * OBS_BIN_DIR is set by cmake/windows/obs-studio-tree.cmake (UTF-8, per configuration).
 */

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <tlhelp32.h>

#include <stdlib.h>
#include <string>

static std::wstring widen(const char *utf8)
{
	const int len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
	if (len <= 1)
		return std::wstring();
	std::wstring out(static_cast<size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), len);
	out.resize(static_cast<size_t>(len) - 1);
	return out;
}

static void append_quoted(std::wstring &cmd, const wchar_t *arg)
{
	cmd += L" \"";
	cmd += arg;
	cmd += L'"';
}

static void show_error(const std::wstring &msg)
{
	MessageBoxW(nullptr, msg.c_str(), L"run-obs", MB_ICONERROR | MB_OK);
}

/* ------------------------------------------------------------------------- */
/* Attaching Visual Studio's debugger (DTE automation, late-bound IDispatch)  */

static DWORD parent_process_id()
{
	const DWORD self = GetCurrentProcessId();
	DWORD parent = 0;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return 0;
	PROCESSENTRY32W entry = {};
	entry.dwSize = sizeof(entry);
	for (BOOL ok = Process32FirstW(snap, &entry); ok; ok = Process32NextW(snap, &entry)) {
		if (entry.th32ProcessID == self) {
			parent = entry.th32ParentProcessID;
			break;
		}
	}
	CloseHandle(snap);
	return parent;
}

/* Visual Studio rejects automation calls while it's busy (it is, right after it starts a
 * debug session), so retry those for a while. */
static HRESULT invoke(IDispatch *obj, const wchar_t *name, WORD flags, VARIANT *arg, VARIANT *result)
{
	DISPID id = 0;
	LPOLESTR member = const_cast<LPOLESTR>(name);
	HRESULT hr = E_FAIL;
	for (int attempt = 0; attempt < 100; attempt++) {
		hr = obj->GetIDsOfNames(IID_NULL, &member, 1, LOCALE_USER_DEFAULT, &id);
		if (SUCCEEDED(hr)) {
			DISPPARAMS params = {arg, nullptr, arg ? 1u : 0u, 0};
			if (result)
				VariantInit(result);
			hr = obj->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &params, result, nullptr, nullptr);
		}
		if (hr != RPC_E_CALL_REJECTED && hr != RPC_E_SERVERCALL_RETRYLATER)
			break;
		Sleep(100);
	}
	return hr;
}

static IDispatch *get_dispatch(IDispatch *obj, const wchar_t *name, VARIANT *arg = nullptr)
{
	VARIANT result;
	if (FAILED(invoke(obj, name, DISPATCH_PROPERTYGET | DISPATCH_METHOD, arg, &result)))
		return nullptr;
	IDispatch *out = nullptr;
	if (result.vt == VT_DISPATCH && result.pdispVal) {
		out = result.pdispVal;
		out->AddRef();
	}
	VariantClear(&result);
	return out;
}

static bool get_long(IDispatch *obj, const wchar_t *name, long *value)
{
	VARIANT result;
	if (FAILED(invoke(obj, name, DISPATCH_PROPERTYGET, nullptr, &result)))
		return false;
	const bool ok = SUCCEEDED(VariantChangeType(&result, &result, 0, VT_I4));
	if (ok)
		*value = result.lVal;
	VariantClear(&result);
	return ok;
}

static IDispatch *find_visual_studio(DWORD vs_pid)
{
	const std::wstring prefix = L"!VisualStudio.DTE.";
	const std::wstring suffix = L":" + std::to_wstring(vs_pid);

	IRunningObjectTable *rot = nullptr;
	if (FAILED(GetRunningObjectTable(0, &rot)))
		return nullptr;
	IEnumMoniker *monikers = nullptr;
	IBindCtx *ctx = nullptr;
	IDispatch *dte = nullptr;

	if (SUCCEEDED(rot->EnumRunning(&monikers)) && SUCCEEDED(CreateBindCtx(0, &ctx))) {
		IMoniker *moniker = nullptr;
		while (!dte && monikers->Next(1, &moniker, nullptr) == S_OK) {
			LPOLESTR display = nullptr;
			if (SUCCEEDED(moniker->GetDisplayName(ctx, nullptr, &display)) && display) {
				const std::wstring name(display);
				CoTaskMemFree(display);
				if (name.size() > prefix.size() + suffix.size() &&
				    name.compare(0, prefix.size(), prefix) == 0 &&
				    name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
					IUnknown *unk = nullptr;
					if (SUCCEEDED(rot->GetObject(moniker, &unk))) {
						unk->QueryInterface(IID_IDispatch, reinterpret_cast<void **>(&dte));
						unk->Release();
					}
				}
			}
			moniker->Release();
		}
	}

	if (ctx)
		ctx->Release();
	if (monikers)
		monikers->Release();
	rot->Release();
	return dte;
}

/* dte.Debugger.LocalProcesses: find the process with target_pid and call Attach() on it. */
static bool attach_visual_studio(DWORD vs_pid, DWORD target_pid)
{
	IDispatch *dte = find_visual_studio(vs_pid);
	if (!dte)
		return false;

	bool attached = false;
	IDispatch *debugger = get_dispatch(dte, L"Debugger");
	IDispatch *processes = debugger ? get_dispatch(debugger, L"LocalProcesses") : nullptr;
	long count = 0;
	if (processes && get_long(processes, L"Count", &count)) {
		for (long i = 1; i <= count && !attached; i++) {
			VARIANT index;
			VariantInit(&index);
			index.vt = VT_I4;
			index.lVal = i;
			IDispatch *process = get_dispatch(processes, L"Item", &index);
			if (!process)
				continue;
			long pid = 0;
			if (get_long(process, L"ProcessID", &pid) && static_cast<DWORD>(pid) == target_pid)
				attached = SUCCEEDED(invoke(process, L"Attach", DISPATCH_METHOD, nullptr, nullptr));
			process->Release();
		}
	}

	if (processes)
		processes->Release();
	if (debugger)
		debugger->Release();
	dte->Release();
	return attached;
}

struct AttachRequest {
	DWORD vs_pid;
	DWORD target_pid;
	bool attached;
};

static DWORD WINAPI attach_thread(LPVOID param)
{
	AttachRequest *req = static_cast<AttachRequest *>(param);
	if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
		req->attached = attach_visual_studio(req->vs_pid, req->target_pid);
		CoUninitialize();
	}
	return 0;
}

/* ------------------------------------------------------------------------- */

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	std::wstring dir = widen(OBS_BIN_DIR);
	for (wchar_t &c : dir) {
		if (c == L'/')
			c = L'\\';
	}
	const std::wstring exe = dir + L"\\obs64.exe";

	std::wstring cmd = L"\"" + exe + L"\" --portable";
	for (int i = 1; i < __argc; i++) {
		if (wcscmp(__wargv[i], L"--portable") != 0)
			append_quoted(cmd, __wargv[i]);
	}

	const bool debugging = IsDebuggerPresent() != FALSE;

	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
		const DWORD err = GetLastError();
		show_error(L"Could not start\n" + exe + L"\n\nError " + std::to_wstring(err) +
			   L". Has obs-studio been built for this configuration?");
		return 1;
	}

	HANDLE job = nullptr;
	/* Function scope: the attach thread may outlive the waits below. */
	AttachRequest req = {parent_process_id(), pi.dwProcessId, false};
	if (debugging) {
		job = CreateJobObjectW(nullptr, nullptr);
		if (job) {
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
			limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
			AssignProcessToJobObject(job, pi.hProcess);
		}

		/* Attach on a worker thread (COM apartment of its own). */
		HANDLE thread = CreateThread(nullptr, 0, attach_thread, &req, 0, nullptr);
		if (thread) {
			WaitForSingleObject(thread, 15000);
			CloseHandle(thread);
		}
		if (!req.attached)
			show_error(L"OBS is running, but Visual Studio's debugger could not be attached to it.\n\n"
				   L"Use Debug > Attach to Process > obs64.exe instead.");
	}

	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 0;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	if (job)
		CloseHandle(job);
	return static_cast<int>(code);
}
