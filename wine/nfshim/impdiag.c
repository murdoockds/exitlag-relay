// Diagnostic for Themida's "Wrong DLL present" (ExitLag 5.24+): when the
// protector's import loader gives up it calls MessageBoxExA. This hooks that
// call (inline jump in user32) and logs what's on the calling thread's stack:
// pointers into modules (as module+offset, and as strings when they point at
// one) and strings stored on the stack itself, so the import it was resolving
// shows up in nfshim.log. Enabled with EXITLAG_IMPDIAG=1; off otherwise.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

void logmsg(const char *fmt, ...);

typedef int(WINAPI *MessageBoxExA_t)(HWND, LPCSTR, LPCSTR, UINT, WORD);
static MessageBoxExA_t target;
static BYTE saved[14];
static int lines;

static int readable(const void *p, size_t n)
{
	MEMORY_BASIC_INFORMATION mbi;
	if (!VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)
		return 0;
	if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))
		return 0;
	return (const BYTE *)p + n <= (const BYTE *)mbi.BaseAddress + mbi.RegionSize;
}

// Copies a printable ASCII (or UTF-16 ASCII) string at p into out; 0 if none.
static int grabString(const BYTE *p, char *out, size_t cap)
{
	if (!readable(p, 2))
		return 0;
	size_t n = 0;
	int wide = p[1] == 0 && p[0] >= 0x20 && p[0] < 0x7f;
	for (const BYTE *q = p; n + 1 < cap && readable(q, wide ? 2 : 1); q += wide ? 2 : 1) {
		BYTE c = *q;
		if (c < 0x20 || c >= 0x7f || (wide && q[1]))
			break;
		out[n++] = (char)c;
	}
	out[n] = 0;
	return n >= 4;
}

static void describe(const char *what, ULONG_PTR v)
{
	if (lines >= 600)
		return;
	char mod[MAX_PATH] = "", str[160] = "";
	HMODULE m;
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                       (LPCSTR)v, &m)) {
		GetModuleFileNameA(m, mod, sizeof mod);
		char *base = strrchr(mod, '\\');
		grabString((const BYTE *)v, str, sizeof str);
		logmsg("impdiag: %s %p = %s+0x%llx%s%s%s", what, (void *)v, base ? base + 1 : mod,
		       (unsigned long long)(v - (ULONG_PTR)m), str[0] ? " \"" : "", str, str[0] ? "\"" : "");
		lines++;
	} else if (grabString((const BYTE *)v, str, sizeof str)) {
		logmsg("impdiag: %s %p -> \"%s\"", what, (void *)v, str);
		lines++;
	}
}

static int WINAPI hook(HWND wnd, LPCSTR text, LPCSTR caption, UINT type, WORD lang)
{
	logmsg("impdiag: MessageBoxExA \"%s\" from %p", text ? text : "", __builtin_return_address(0));
	describe("caller", (ULONG_PTR)__builtin_return_address(0));
	NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
	ULONG_PTR *sp = (ULONG_PTR *)__builtin_frame_address(0), *top = (ULONG_PTR *)tib->StackBase;
	char label[32];
	for (ULONG_PTR *p = sp; p < top && lines < 600; p++) {
		wsprintfA(label, "[sp+%x]", (unsigned)((BYTE *)p - (BYTE *)sp));
		describe(label, *p);
		char s[160];
		if (grabString((const BYTE *)p, s, sizeof s) && strlen(s) >= 5) {
			logmsg("impdiag: %s inline \"%s\"", label, s);
			lines++;
			p += strlen(s) / 8;
		}
	}
	// Put user32 back and show the box as usual.
	DWORD old;
	VirtualProtect((void *)target, sizeof saved, PAGE_EXECUTE_READWRITE, &old);
	memcpy((void *)target, saved, sizeof saved);
	VirtualProtect((void *)target, sizeof saved, old, &old);
	FlushInstructionCache(GetCurrentProcess(), (void *)target, sizeof saved);
	return target(wnd, text, caption, type, lang);
}

void impdiagInstall(void)
{
	char on[8];
	if (!GetEnvironmentVariableA("EXITLAG_IMPDIAG", on, sizeof on) || on[0] != '1')
		return;
	HMODULE u = LoadLibraryA("user32.dll");
	target = u ? (MessageBoxExA_t)GetProcAddress(u, "MessageBoxExA") : NULL;
	if (!target)
		return;
	// jmp [rip+0]; dq hook
	BYTE patch[14] = {0xff, 0x25, 0, 0, 0, 0};
	ULONG_PTR h = (ULONG_PTR)hook;
	memcpy(patch + 6, &h, 8);
	DWORD old;
	memcpy(saved, (void *)target, sizeof saved);
	VirtualProtect((void *)target, sizeof patch, PAGE_EXECUTE_READWRITE, &old);
	memcpy((void *)target, patch, sizeof patch);
	VirtualProtect((void *)target, sizeof patch, old, &old);
	FlushInstructionCache(GetCurrentProcess(), (void *)target, sizeof patch);
	logmsg("impdiag: MessageBoxExA hooked");
}
