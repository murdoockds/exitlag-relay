// Adds exports Wine's DLLs lack, in memory, before ExitLag.exe's own import
// loader runs.
//
// Since 5.24 ExitLag.exe is Themida-packed: the protector resolves the real
// imports itself by walking each DLL's export table, and an import it can't
// resolve stops it with "An Error has ocurred while loading imports. Wrong
// DLL present." (Wine's loader only puts a stub in for a missing import;
// Themida doesn't.) This DLL is loaded first, so its DllMain rebuilds the
// export directory of each affected DLL with the missing names added.
//
// Export RVAs are 32-bit and unsigned, so the new directory and the stand-in
// functions go in memory allocated just past the DLL's image, and the image
// is made to cover it: SizeOfImage in the PE header and in the loader's module
// entry (a resolved address outside the module counts as a wrong DLL too).
// The stand-ins are a few bytes of code each, not jumps elsewhere. Wine's
// GetProcAddress reads the same table, so it finds them as well.
//
// The same rebuild also points existing exports at hooks (exportfixRedirect),
// for the shim's hooks on ExitLag.exe's imports.
//
// A DLL Themida rejects shows up as its base on the stack at that error
// (EXITLAG_IMPDIAG=1, impdiag.c); add it to gen-exportfix.sh's list.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <stdlib.h>
#include <string.h>

void logmsg(const char *fmt, ...);

typedef struct {
	const char *dll, *name;
	BYTE code[16];
	int len;
} Export;

// mov eax, ERROR_NOT_FOUND (1168); ret
#define RET_NOT_FOUND {0xb8, 0x90, 0x04, 0x00, 0x00, 0xc3}, 6
// mov eax, ERROR_NOT_SUPPORTED (50); ret
#define RET_NOT_SUPPORTED {0xb8, 0x32, 0x00, 0x00, 0x00, 0xc3}, 6

// Stand-ins with a specific answer; every other missing name (from
// exportfix-names.h) gets ERROR_NOT_SUPPORTED.
static const Export special[] = {
    // ExitLag asks which program owns a UDP socket; Wine has the TCP ones only.
    {"iphlpapi.dll", "GetOwnerModuleFromUdpEntry", RET_NOT_FOUND},
    {"iphlpapi.dll", "GetOwnerModuleFromUdp6Entry", RET_NOT_FOUND},
};

#include "exportfix-names.h" // missing[]: per DLL, the names to add

// Existing exports pointed at a hook instead (exportfixRedirect): for
// ExitLag.exe, whose packed imports can't be hooked in its import table.
typedef struct {
	const char *dll, *name;
	void *fn;
} Redirect;
static Redirect redirects[32];
static int nRedirects;

typedef struct {
	const char *name;
	DWORD nameRva; // where the string is, relative to the DLL base
	WORD ordinal;  // index into the address table
} Name;

static int byName(const void *a, const void *b)
{
	return strcmp(((const Name *)a)->name, ((const Name *)b)->name);
}

// Right after the image (allocation granularity permitting), so the image can
// be extended over it and (block - base) fits an RVA.
static BYTE *allocAfter(BYTE *base, DWORD sizeOfImage, SIZE_T size)
{
	ULONG_PTR p = ((ULONG_PTR)base + sizeOfImage + 0xffff) & ~(ULONG_PTR)0xffff;
	for (int i = 0; i < 4096; i++, p += 0x10000) {
		BYTE *b = VirtualAlloc((void *)p, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
		if (b)
			return b;
	}
	return NULL;
}

// The loader's own record of the module's size (PEB module list).
typedef struct {
	LIST_ENTRY InLoadOrderLinks, InMemoryOrderLinks, InInitializationOrderLinks;
	void *DllBase, *EntryPoint;
	ULONG SizeOfImage;
} LdrEntry;

static void setLdrSize(void *base, ULONG size)
{
	PEB *peb = NtCurrentTeb()->ProcessEnvironmentBlock;
	LIST_ENTRY *head = (LIST_ENTRY *)((BYTE *)peb->Ldr + 0x10); // InLoadOrderModuleList
	for (LIST_ENTRY *e = head->Flink; e != head; e = e->Flink) {
		LdrEntry *le = (LdrEntry *)e;
		if (le->DllBase == base) {
			le->SizeOfImage = size;
			return;
		}
	}
}

static void patchModule(const char *dll, const Export *const *add, int nAdd)
{
	HMODULE m = GetModuleHandleA(dll);
	if (!m)
		m = LoadLibraryA(dll);
	if (!m) {
		logmsg("exportfix: %s isn't available", dll);
		return;
	}
	BYTE *base = (BYTE *)m;
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
	IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
	if (!dir->VirtualAddress)
		return;
	IMAGE_EXPORT_DIRECTORY *ed = (IMAGE_EXPORT_DIRECTORY *)(base + dir->VirtualAddress);
	DWORD *funcs = (DWORD *)(base + ed->AddressOfFunctions);
	DWORD *names = (DWORD *)(base + ed->AddressOfNames);
	WORD *ords = (WORD *)(base + ed->AddressOfNameOrdinals);
	DWORD oldLo = dir->VirtualAddress, oldHi = dir->VirtualAddress + dir->Size;

	// Only the names that are really missing (a newer Wine may have them).
	const Export **todo = malloc(sizeof *todo * nAdd);
	int n = 0;
	for (int i = 0; i < nAdd; i++) {
		int found = 0;
		for (DWORD j = 0; j < ed->NumberOfNames && !found; j++)
			found = !strcmp((char *)(base + names[j]), add[i]->name);
		if (!found)
			todo[n++] = add[i];
	}
	// Redirects: index into the address table of each name, by name.
	DWORD redirIdx[32];
	void *redirFn[32];
	int r = 0;
	for (int k = 0; k < nRedirects; k++) {
		if (_stricmp(redirects[k].dll, dll))
			continue;
		for (DWORD j = 0; j < ed->NumberOfNames; j++)
			if (!strcmp((char *)(base + names[j]), redirects[k].name)) {
				redirIdx[r] = ords[j], redirFn[r++] = redirects[k].fn;
				break;
			}
	}
	if (!n && !r) {
		free(todo);
		return;
	}

	// The new block: code, then the directory, address table, name table,
	// ordinals and strings (new names, plus forwarder strings, which must
	// stay inside the directory's range to still read as forwarders).
	DWORD nFuncs = ed->NumberOfFunctions + n, nNames = ed->NumberOfNames + n;
	SIZE_T strBytes = 0;
	for (int i = 0; i < n; i++)
		strBytes += strlen(todo[i]->name) + 1;
	for (DWORD i = 0; i < ed->NumberOfFunctions; i++)
		if (funcs[i] >= oldLo && funcs[i] < oldHi)
			strBytes += strlen((char *)(base + funcs[i])) + 1;
	SIZE_T codeBytes = 16 * (n + r);
	SIZE_T size = codeBytes + sizeof(IMAGE_EXPORT_DIRECTORY) + 4 * nFuncs + 4 * nNames + 2 * nNames + strBytes + 64;
	size = (size + 0xfff) & ~(SIZE_T)0xfff;
	BYTE *blk = allocAfter(base, nt->OptionalHeader.SizeOfImage, size);
	if (!blk || (ULONG_PTR)(blk + size - base) > 0xffffffffu) {
		logmsg("exportfix: no memory near %s", dll);
		free(todo);
		return;
	}
#define RVA(p) ((DWORD)((BYTE *)(p) - base))
	BYTE *code = blk;
	IMAGE_EXPORT_DIRECTORY *ned = (IMAGE_EXPORT_DIRECTORY *)(blk + codeBytes);
	DWORD *nfuncs = (DWORD *)(ned + 1);
	DWORD *nnames = nfuncs + nFuncs;
	WORD *nords = (WORD *)(nnames + nNames);
	char *str = (char *)(nords + nNames);

	*ned = *ed;
	ned->NumberOfFunctions = nFuncs;
	ned->NumberOfNames = nNames;
	ned->AddressOfFunctions = RVA(nfuncs);
	ned->AddressOfNames = RVA(nnames);
	ned->AddressOfNameOrdinals = RVA(nords);

	for (DWORD i = 0; i < ed->NumberOfFunctions; i++) {
		nfuncs[i] = funcs[i];
		if (funcs[i] >= oldLo && funcs[i] < oldHi) {
			strcpy(str, (char *)(base + funcs[i]));
			nfuncs[i] = RVA(str);
			str += strlen(str) + 1;
		}
	}
	Name *list = malloc(sizeof *list * nNames);
	for (DWORD j = 0; j < ed->NumberOfNames; j++)
		list[j] = (Name){(char *)(base + names[j]), names[j], ords[j]};
	for (int i = 0; i < n; i++) {
		BYTE *c = code + 16 * i;
		memcpy(c, todo[i]->code, todo[i]->len);
		DWORD idx = ed->NumberOfFunctions + i;
		nfuncs[idx] = RVA(c);
		strcpy(str, todo[i]->name);
		list[ed->NumberOfNames + i] = (Name){str, RVA(str), (WORD)idx};
		str += strlen(str) + 1;
	}
	for (int k = 0; k < r; k++) {
		BYTE *c = code + 16 * (n + k); // jmp [rip+0]; dq hook
		c[0] = 0xff, c[1] = 0x25;
		memset(c + 2, 0, 4);
		memcpy(c + 6, &redirFn[k], 8);
		nfuncs[redirIdx[k]] = RVA(c);
	}
	// The loader (and Themida) binary-search the names.
	qsort(list, nNames, sizeof *list, byName);
	for (DWORD j = 0; j < nNames; j++)
		nnames[j] = list[j].nameRva, nords[j] = list[j].ordinal;
	free(list);
	FlushInstructionCache(GetCurrentProcess(), code, codeBytes);
	DWORD old;
	VirtualProtect(blk, size, PAGE_EXECUTE_READ, &old);

	if (!VirtualProtect(nt, sizeof *nt, PAGE_READWRITE, &old)) {
		logmsg("exportfix: can't write %s's header", dll);
		free(todo);
		return;
	}
	dir->VirtualAddress = RVA(ned);
	dir->Size = (DWORD)((BYTE *)str - (BYTE *)ned);
	nt->OptionalHeader.SizeOfImage = RVA(blk + size);
	VirtualProtect(nt, sizeof *nt, old, &old);
	setLdrSize(base, RVA(blk + size));
#undef RVA
	logmsg("exportfix: added %d exports to %s, redirected %d", n, dll, r);
	free(todo);
}

// Points dll!name at fn from exportfixInstall on; returns the original.
void *exportfixRedirect(const char *dll, const char *name, void *fn)
{
	HMODULE m = GetModuleHandleA(dll);
	if (!m)
		m = LoadLibraryA(dll);
	void *orig = m ? (void *)GetProcAddress(m, name) : NULL;
	if (!orig || nRedirects == sizeof redirects / sizeof *redirects)
		return NULL;
	redirects[nRedirects++] = (Redirect){dll, name, fn};
	return orig;
}

void exportfixInstall(void)
{
	for (size_t d = 0; d < sizeof missing / sizeof *missing; d++) {
		size_t cap = missing[d].n + sizeof special / sizeof *special;
		Export *all = calloc(cap, sizeof *all);
		const Export **list = malloc(sizeof *list * cap);
		int n = 0;
		for (size_t i = 0; i < sizeof special / sizeof *special; i++)
			if (!_stricmp(special[i].dll, missing[d].dll))
				list[n++] = &special[i];
		for (size_t i = 0; i < missing[d].n; i++) {
			int dup = 0;
			for (int j = 0; j < n && !dup; j++)
				dup = !strcmp(list[j]->name, missing[d].names[i]);
			if (dup)
				continue;
			all[i] = (Export){missing[d].dll, missing[d].names[i], RET_NOT_SUPPORTED};
			list[n++] = &all[i];
		}
		patchModule(missing[d].dll, list, n);
		free(list); // the names stay: they're static strings, copied by patchModule
		free(all);
	}
	// Redirects in DLLs with nothing missing.
	for (int k = 0; k < nRedirects; k++) {
		int seen = 0;
		for (size_t d = 0; d < sizeof missing / sizeof *missing && !seen; d++)
			seen = !_stricmp(missing[d].dll, redirects[k].dll);
		for (int j = 0; j < k && !seen; j++)
			seen = !_stricmp(redirects[j].dll, redirects[k].dll);
		if (!seen)
			patchModule(redirects[k].dll, NULL, 0);
	}
}
