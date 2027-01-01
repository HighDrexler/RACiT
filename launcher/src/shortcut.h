// A game's own shortcut (Windows): "<launcher>.exe" --play <game> on the desktop, in the Start menu or in a folder the
// player picks. It starts the game through the launcher's own Store::launch, so settings, mods, saves, the backup before
// each session and the build are the ones the launcher uses at that moment (app.cpp, shortcut_play).
#pragma once
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include "util.h"

static fs::path known_folder(const KNOWNFOLDERID& id)
{
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p) r = p;
    CoTaskMemFree(p);
    return r;
}

// "" = made (or made again over the old one).
static std::string write_shortcut(const fs::path& lnk, const fs::path& exe, const std::wstring& args, const fs::path& icon, const std::wstring& says)
{
    IShellLinkW* l = nullptr; IPersistFile* f = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l));
    if (SUCCEEDED(hr)) hr = l->SetPath(exe.c_str());
    if (SUCCEEDED(hr)) hr = l->SetArguments(args.c_str());
    if (SUCCEEDED(hr)) hr = l->SetWorkingDirectory(exe.parent_path().c_str());
    if (SUCCEEDED(hr)) hr = l->SetDescription(says.c_str());
    if (SUCCEEDED(hr)) hr = l->SetIconLocation(icon.empty() ? exe.c_str() : icon.c_str(), 0);
    if (SUCCEEDED(hr)) hr = l->QueryInterface(IID_PPV_ARGS(&f));
    if (SUCCEEDED(hr)) hr = f->Save(lnk.c_str(), TRUE);
    if (f) f->Release();
    if (l) l->Release();
    if (FAILED(hr)) { char hx[16]; snprintf(hx, sizeof hx, "0x%08lX", (unsigned long)hr); return "Windows did not make the shortcut " + u8(lnk) + " (error " + hx + ")."; }
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, lnk.c_str(), nullptr);   // an old icon goes
    return {};
}
