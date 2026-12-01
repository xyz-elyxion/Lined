// The WebView2 SDK header includes "EventToken.h" with that exact spelling.
// The Windows SDK provides it, and MSVC resolves it from there; mingw-w64 ships
// the same header as "eventtoken.h", so this shim keeps the mingw build working.
#pragma once
#include <eventtoken.h>
