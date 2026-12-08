#pragma once

struct emb {
	int reuse_last;
	char* file_name;
	char* extraction_subdir;
};

struct emb embeddable_fixed[] = {
#if defined(OPT_M32)
	{ 0, INSTALLER_PATH_32 "\\installer_x86.exe", "." },
#endif
#if defined(OPT_M64)
	{ 0, INSTALLER_PATH_64 "\\installer_x64.exe", "." },
#endif
	{ 0, "winusb.inf.in", "" },
	{ 0, "libusb0.inf.in", "" },
	{ 0, "libusbk.inf.in", "" },
	{ 0, "usbser.inf.in", "" },
	{ 0, "winusb.cat.in", "" },
	{ 0, "libusb0.cat.in", "" },
	{ 0, "libusbk.cat.in", "" },
	{ 0, "usbser.cat.in", "" },
};
