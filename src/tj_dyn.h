#ifndef XUDP_TJ_DYN_H
#define XUDP_TJ_DYN_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>

/* TurboJPEG 2.x/3.x ABI constants */
#define TJPF_RGB         0
#define TJPF_BGR         1
#define TJPF_RGBX        2
#define TJPF_BGRX        8

#define TJSAMP_444       0
#define TJSAMP_422       1
#define TJSAMP_420       2

#define TJFLAG_BOTTOMUP  2
#define TJFLAG_NOREALLOC 1024
#define TJFLAG_FASTDCT   2048

typedef void *tjhandle;

typedef tjhandle (*pfn_tjInitCompress)(void);
typedef int (*pfn_tjCompress2)(tjhandle handle, const unsigned char *srcBuf,
			       int width, int pitch, int height, int pixelFormat,
			       unsigned char **jpegBuf, unsigned long *jpegSize,
			       int jpegSubsamp, int jpegQual, int flags);
typedef tjhandle (*pfn_tjInitDecompress)(void);
typedef int (*pfn_tjDecompressHeader3)(tjhandle handle,
					 const unsigned char *jpegBuf,
					 unsigned long jpegSize, int *width,
					 int *height, int *jpegSubsamp,
					 int *jpegColorspace);
typedef int (*pfn_tjDecompress2)(tjhandle handle, const unsigned char *jpegBuf,
				 unsigned long jpegSize, unsigned char *dstBuf,
				 int width, int pitch, int height,
				 int pixelFormat, int flags);
typedef int (*pfn_tjDestroy)(tjhandle handle);
typedef unsigned long (*pfn_tjBufSize)(int width, int height, int jpegSubsamp);
typedef unsigned char *(*pfn_tjAlloc)(int bytes);
typedef void (*pfn_tjFree)(unsigned char *buffer);

typedef struct tj_api {
	HMODULE dll;
	bool owns_handle;
	pfn_tjInitCompress tjInitCompress;
	pfn_tjCompress2 tjCompress2;
	pfn_tjInitDecompress tjInitDecompress;
	pfn_tjDecompressHeader3 tjDecompressHeader3;
	pfn_tjDecompress2 tjDecompress2;
	pfn_tjDestroy tjDestroy;
	pfn_tjBufSize tjBufSize;
	pfn_tjAlloc tjAlloc;
	pfn_tjFree tjFree;
} tj_api_t;

static inline bool tj_resolve_symbols(tj_api_t *api, HMODULE mod)
{
	api->tjInitCompress =
		(pfn_tjInitCompress)GetProcAddress(mod, "tjInitCompress");
	api->tjCompress2 = (pfn_tjCompress2)GetProcAddress(mod, "tjCompress2");
	api->tjInitDecompress =
		(pfn_tjInitDecompress)GetProcAddress(mod, "tjInitDecompress");
	api->tjDecompressHeader3 = (pfn_tjDecompressHeader3)GetProcAddress(
		mod, "tjDecompressHeader3");
	api->tjDecompress2 =
		(pfn_tjDecompress2)GetProcAddress(mod, "tjDecompress2");
	api->tjDestroy = (pfn_tjDestroy)GetProcAddress(mod, "tjDestroy");
	api->tjBufSize = (pfn_tjBufSize)GetProcAddress(mod, "tjBufSize");
	api->tjAlloc = (pfn_tjAlloc)GetProcAddress(mod, "tjAlloc");
	api->tjFree = (pfn_tjFree)GetProcAddress(mod, "tjFree");

	return api->tjInitCompress && api->tjCompress2 &&
	       api->tjInitDecompress && api->tjDecompressHeader3 &&
	       api->tjDecompress2 && api->tjDestroy && api->tjBufSize &&
	       api->tjAlloc && api->tjFree;
}

static inline void tj_unload_dll(tj_api_t *api)
{
	if (!api)
		return;
	if (api->dll && api->owns_handle)
		FreeLibrary(api->dll);
	ZeroMemory(api, sizeof(*api));
}

static inline bool tj_load_dll(tj_api_t *api, const wchar_t *plugin_dir,
			       wchar_t *loaded_path, size_t path_cap)
{
	if (!api)
		return false;
	ZeroMemory(api, sizeof(*api));
	if (loaded_path && path_cap > 0)
		loaded_path[0] = L'\0';

	HMODULE mod = GetModuleHandleW(L"turbojpeg.dll");
	bool owns = false;

	if (mod && tj_resolve_symbols(api, mod)) {
		api->dll = mod;
		api->owns_handle = false;
		if (loaded_path && path_cap > 0)
			GetModuleFileNameW(mod, loaded_path, (DWORD)path_cap);
		return true;
	}

	const wchar_t *candidates[3] = {L"turbojpeg.dll", NULL,
					L"C:\\libjpeg-turbo64\\bin\\turbojpeg.dll"};
	wchar_t plugin_candidate[MAX_PATH];
	if (plugin_dir && plugin_dir[0] != L'\0') {
		size_t len = wcslen(plugin_dir);
		bool has_sep = (len > 0 && (plugin_dir[len - 1] == L'\\' ||
					    plugin_dir[len - 1] == L'/'));
		if (len + 16 < MAX_PATH) {
			swprintf_s(plugin_candidate, MAX_PATH,
				   has_sep ? L"%sturbojpeg.dll"
					   : L"%s\\turbojpeg.dll",
				   plugin_dir);
			candidates[1] = plugin_candidate;
		}
	}

	for (int i = 0; i < 3; i++) {
		if (!candidates[i])
			continue;
		mod = LoadLibraryW(candidates[i]);
		if (!mod)
			continue;
		owns = true;
		if (tj_resolve_symbols(api, mod)) {
			api->dll = mod;
			api->owns_handle = owns;
			if (loaded_path && path_cap > 0)
				GetModuleFileNameW(mod, loaded_path,
						   (DWORD)path_cap);
			return true;
		}
		FreeLibrary(mod);
	}

	ZeroMemory(api, sizeof(*api));
	return false;
}

#endif /* XUDP_TJ_DYN_H */
