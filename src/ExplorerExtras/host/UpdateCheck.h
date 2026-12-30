// UpdateCheck.h - asks GitHub whether a newer release is out, and downloads the
// release's standalone executable when the user chooses to install it.
//
// The repository is public, so the releases API answers without a token. The
// one request is a GET of the latest release; what comes back is compared with
// this copy's own version resource, which is what the release workflow stamps.
#pragma once

#include <windows.h>

#include <string>

namespace ee {

// The release's page on GitHub, where its download is.
std::wstring ReleasePage(const std::wstring& tag);

// Downloads the standalone x64 executable attached to the release named |tag|
// into the temporary folder and returns its path. Returns an empty string on
// failure, with a readable reason in |error| when it is not null. Blocking: run
// it off the UI thread.

// Checks on a thread of its own and returns at once. When the latest release is
// newer than this copy, |window| is posted |message| with a heap-allocated
// std::wstring of its tag in lParam, which the receiver deletes. Otherwise
// nothing is posted: up to date, offline and GitHub saying no all come to the
// same thing here, which is that there is nothing to tell anyone. The log says
// which it was.
void CheckForUpdateAsync(HWND window, UINT message);

std::wstring DownloadReleaseExe(const std::wstring& tag, std::wstring* error);

}  // namespace ee
