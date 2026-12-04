#include "app_window.h"

#include <memory>
#include <string>

#include <shellapi.h>
#include <windows.h>

#include <winrt/base.h>

namespace {

struct ScopedStaApartment {
    ScopedStaApartment() {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
    }
    ~ScopedStaApartment() {
        winrt::uninit_apartment();
    }
    ScopedStaApartment(const ScopedStaApartment&) = delete;
    ScopedStaApartment& operator=(const ScopedStaApartment&) = delete;
};

struct LocalFreeDeleter {
    void operator()(void* ptr) const noexcept {
        if (ptr) {
            LocalFree(ptr);
        }
    }
};

std::wstring ParseInitialPdfPath() {
    int argc = 0;
    std::unique_ptr<LPWSTR, LocalFreeDeleter> argv(CommandLineToArgvW(GetCommandLineW(), &argc));
    if (!argv || argc < 2) {
        return {};
    }
    return argv.get()[1];
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCmd) {
    ScopedStaApartment sta;

    reader::AppWindow window;
    if (!window.Create(instance, showCmd, ParseInitialPdfPath())) {
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (window.AcceleratorTable() &&
            TranslateAcceleratorW(window.FrameHwnd(), window.AcceleratorTable(), &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return static_cast<int>(msg.wParam);
}
