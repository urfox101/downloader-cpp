#pragma once

#include <array>
#include <cstddef>
#include <string_view>

namespace dl::ui {

enum class Lang : std::size_t {
    ZhTw = 0,
    En = 1,
};

enum class StrKey : std::size_t {
    AppTitle,
    TbAdd, TbStart, TbPause, TbStartAll, TbPauseAll,
    TbDelete, TbClearCompleted, TbSettings, TbCompact, TbLang,
    SearchPlaceholder,
    FilterAll, FilterActive, FilterCompleted,
    CatVideo, CatMusic, CatArchives, CatDocuments, CatPrograms, CatImages, CatOther,
    ColName, ColSize, ColProgress, ColSpeed, ColEta, ColStatus, ColIntegrity,
    StatusQueued, StatusDownloading, StatusPaused, StatusVerifying, StatusCompleted, StatusError,
    VerifyVerified, VerifyFailed, VerifyNone, VerifyUnverified, VerifyRunning,
    StatusHint, TrayRestore, TrayCompact, TrayExit,
    AddTitle, AddUrlsLabel, AddDirLabel, AddConnsLabel, AddChecksumLabel, AddOk, AddCancel,
    MenuOpenFolder, MenuCopyUrl, MenuRegisterBrowser,
    Count
};

class I18n {
public:
    static Lang current() noexcept { return current_; }
    static void set_language(Lang lang) noexcept { current_ = lang; }
    static void toggle() noexcept {
        current_ = (current_ == Lang::ZhTw) ? Lang::En : Lang::ZhTw;
    }
    static std::wstring_view tr(StrKey key) noexcept {
        return kTable[static_cast<std::size_t>(key)][static_cast<std::size_t>(current_)];
    }

private:
    static inline Lang current_ = Lang::ZhTw;

    static constexpr std::array<std::array<std::wstring_view, 2>,
                                static_cast<std::size_t>(StrKey::Count)>
        kTable = {{
            {L"Downloader C++20", L"Downloader C++20"},
            {L"新增", L"Add"},
            {L"開始", L"Start"},
            {L"暫停", L"Pause"},
            {L"全部開始", L"Start All"},
            {L"全部暫停", L"Pause All"},
            {L"刪除", L"Delete"},
            {L"清除已完成", L"Clear Done"},
            {L"註冊瀏覽器", L"Browser Host"},
            {L"精簡視窗", L"Compact"},
            {L"EN", L"繁中"},
            {L"搜尋下載（名稱或網址）...", L"Search downloads (name or URL)..."},
            {L"全部下載", L"All downloads"},
            {L"進行中", L"Active"},
            {L"已完成", L"Completed"},
            {L"影片", L"Video"},
            {L"音樂", L"Music"},
            {L"壓縮檔", L"Archives"},
            {L"文件", L"Documents"},
            {L"程式", L"Programs"},
            {L"圖片", L"Images"},
            {L"其他", L"Other"},
            {L"名稱", L"Name"},
            {L"大小", L"Size"},
            {L"進度", L"Progress"},
            {L"速度", L"Speed"},
            {L"剩餘時間", L"ETA"},
            {L"狀態", L"Status"},
            {L"完整性", L"Integrity"},
            {L"排隊中", L"Queued"},
            {L"下載中", L"Downloading"},
            {L"已暫停", L"Paused"},
            {L"驗證中", L"Verifying"},
            {L"已完成", L"Completed"},
            {L"錯誤", L"Error"},
            {L"已驗證", L"Verified"},
            {L"驗證失敗", L"Failed"},
            {L"無校驗碼", L"No checksum"},
            {L"未驗證", L"Unverified"},
            {L"驗證中...", L"Verifying..."},
            {L"雙擊已完成項目可定位檔案 · Ctrl+N 新增 · Ctrl+F 搜尋 · Space 開始/暫停",
             L"Double-click completed item to reveal · Ctrl+N Add · Ctrl+F Search · Space Toggle"},
            {L"還原主視窗", L"Restore Main Window"},
            {L"浮動精簡視窗", L"Compact Window"},
            {L"退出", L"Exit"},
            {L"新增下載", L"Add Download"},
            {L"網址（可一次貼上多行）：", L"URLs (one per line):"},
            {L"儲存資料夾：", L"Save folder:"},
            {L"連線數 (1-32)：", L"Connections (1-32):"},
            {L"校驗碼（選填，自動判斷演算法）：", L"Checksum (optional):"},
            {L"開始下載", L"Download"},
            {L"取消", L"Cancel"},
            {L"開啟檔案位置", L"Reveal in Explorer"},
            {L"複製網址", L"Copy URL"},
            {L"註冊瀏覽器擴充功能連線元件", L"Register Browser Native Host"},
        }};
};

}  // namespace dl::ui
