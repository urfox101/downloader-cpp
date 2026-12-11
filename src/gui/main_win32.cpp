#include <windows.h>
#include <commctrl.h>

#include "dlcore/util.hpp"
#include "main_window.hpp"
#include "resource_ids.hpp"
#include "win32_raii.hpp"

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int) {
    dl::ui::enable_per_monitor_dpi();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES |
                ICC_TAB_CLASSES;
    InitCommonControlsEx(&icc);

    dl::ui::GdiplusScope gdip;
    dl::ui::MainWindow win(hinst, dlcore::default_state_dir());
    if (!win.create()) {
        CoUninitialize();
        return 1;
    }

    ACCEL accels[] = {
        {FCONTROL | FVIRTKEY, 'N', dl::ui::IDM_ADD},
        {FCONTROL | FSHIFT | FVIRTKEY, 'V', dl::ui::IDM_PASTE_ADD},
        {FCONTROL | FVIRTKEY, 'F', dl::ui::IDM_FOCUS_SEARCH},
        {FCONTROL | FVIRTKEY, VK_OEM_COMMA, dl::ui::IDM_SETTINGS},
        {FALT | FVIRTKEY, VK_RETURN, dl::ui::IDM_TASK_PROPERTIES},
    };
    HACCEL hacc = CreateAcceleratorTableW(accels, ARRAYSIZE(accels));

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!hacc || !TranslateAcceleratorW(win.hwnd(), hacc, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (hacc) DestroyAcceleratorTable(hacc);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
