#pragma once

#include "dlcore/task.hpp"

#include <cstddef>
#include <iterator>
#include <optional>
#include <string_view>

namespace dl::ui {

enum class Lang : std::size_t {
    ZhTw = 0,
    En = 1,
};

enum class StrKey : std::size_t {
    AppTitle,

    // Top Menu Bar
    MenuFile,
    MenuTask,
    MenuQueue,
    MenuView,
    MenuTools,
    MenuHelp,

    MenuAdd,
    MenuPasteAdd,
    MenuImportQueue,
    MenuExportQueue,
    MenuMinimizeTray,
    MenuExit,

    MenuStart,
    MenuPause,
    MenuToggle,
    MenuTaskProperties,
    MenuOpenFile,
    MenuOpenFolder,
    MenuCopyUrl,
    MenuDelete,
    MenuDeleteWithFile,

    MenuStartAll,
    MenuPauseAll,
    MenuClearCompleted,
    MenuSpeedMode,

    MenuCompact,
    MenuToggleLang,

    MenuSettings,
    MenuRegisterBrowser,
    MenuUnregisterBrowser,

    MenuAbout,

    // Toolbar labels & tooltips
    TbAdd,
    TbStart,
    TbPause,
    TbStartAll,
    TbPauseAll,
    TbDelete,
    TbClearCompleted,
    TbSettings,

    TipAdd,
    TipStart,
    TipPause,
    TipStartAll,
    TipPauseAll,
    TipDelete,
    TipClearCompleted,
    TipSettings,

    SearchPlaceholder,

    // Sidebar filters / categories
    FilterAll,
    FilterActive,
    FilterCompleted,
    CatVideo,
    CatMusic,
    CatArchives,
    CatDocuments,
    CatPrograms,
    CatImages,
    CatOther,

    // ListView columns
    ColName,
    ColSize,
    ColProgress,
    ColSpeed,
    ColEta,
    ColStatus,
    ColIntegrity,

    // Statuses & Integrity
    StatusQueued,
    StatusDownloading,
    StatusPaused,
    StatusVerifying,
    StatusCompleted,
    StatusError,

    VerifyVerified,
    VerifyFailed,
    VerifyNone,
    VerifyUnverified,
    VerifyRunning,

    // Traffic modes, Priorities, Conflict policies
    TrafficCustom,
    TrafficLow,
    TrafficMedium,
    TrafficHigh,

    PriorityLow,
    PriorityNormal,
    PriorityHigh,

    ConflictRename,
    ConflictOverwrite,
    ConflictSkip,

    // Detail panel & Status bar
    DetailPropsBtn,
    DetailFolderBtn,
    DetailCopyUrlBtn,
    DetailConnsLabel,
    DetailPriorityLabel,
    DetailLimitLabel,
    DetailUnlimited,
    StatusTrafficMode,

    // System Tray
    TrayRestore,
    TrayCompact,
    TrayExit,

    // Add Download Dialog
    AddTitle,
    AddUrlsLabel,
    AddDirLabel,
    AddBrowse,
    AddConnsLabel,
    AddSpeedLimitLabel,
    AddPriorityLabel,
    AddConflictLabel,
    AddChecksumLabel,
    AddStartNow,
    AddAdvancedHeader,
    AddRefererLabel,
    AddUserAgentLabel,
    AddCookieLabel,
    AddMirrorsLabel,
    AddOk,
    AddCancel,
    AddErrEmptyUrl,
    AddErrInvalidUrl,
    AddErrInvalidConns,
    AddErrInvalidSpeed,
    AddErrInvalidDir,
    AddErrAddFailed,
    AddErrInvalidChecksum,
    AddErrInvalidMirror,

    // Settings Dialog (3 tabs)
    SettingsTitle,
    SettingsTabGeneral,
    SettingsTabBandwidth,
    SettingsTabAutomation,
    SettingsSave,
    SettingsCancel,
    SettingsValidationTitle,

    SettingsLangLabel,
    LangZhTw,
    LangEn,
    SettingsDownloadDirLabel,
    SettingsCategoryFolders,
    SettingsConflictLabel,
    SettingsMaxConcurrentLabel,
    SettingsMaxConnsLabel,
    SettingsRetriesLabel,
    SettingsAutoVerify,
    SettingsLaunchAtLogin,

    SettingsTrafficModeLabel,
    SettingsLowPresetLabel,
    SettingsMedPresetLabel,
    SettingsHighPresetLabel,
    SettingsGlobalLimitLabel,
    SettingsPerDlLimitLabel,
    SettingsProxyLabel,
    SettingsScheduleEnabled,
    SettingsScheduleStart,
    SettingsScheduleStop,
    SettingsSpeedHintKbs,

    SettingsWatchClipboard,
    SettingsAutoDownloadClipboard,
    SettingsRemoteEnabled,
    SettingsRemoteBind,
    SettingsRemoteToken,
    SettingsBrowserSection,
    SettingsBrowserRegistered,
    SettingsBrowserNotRegistered,
    SettingsRegisterBtn,
    SettingsUnregisterBtn,
    SettingsRegisterSuccess,
    SettingsUnregisterSuccess,
    SettingsRegisterFail,
    SettingsUnregisterFail,
    SettingsErrInvalidDir,
    SettingsErrInvalidConcurrent,
    SettingsErrInvalidRetries,
    SettingsErrInvalidSchedule,
    SettingsErrInvalidRemoteBind,
    SettingsErrInvalidRemoteToken,
    RemoteStartFailed,
    SettingsTabModules,
    ModulesEnable,
    ModulesColId,
    ModulesColVersion,
    ModulesColStatus,
    ModulesColSha,
    ModulesApprove,
    ModulesRevoke,
    ModulesOpenFolder,
    ModulesHint,
    ModulesBuiltin,
    ModulesApproved,
    ModulesNotApproved,
    ModulesProblem,
    ModulesApproveConfirm,
    ModulesSelectFirst,

    // Task Properties & Log Dialog
    TaskDlgTitle,
    TaskLblName,
    TaskLblUrl,
    TaskLblSavePath,
    TaskLblStatus,
    TaskLblCategory,
    TaskLblResumable,
    TaskYes,
    TaskNo,
    TaskLblProgress,
    TaskLblIntegrity,
    TaskLblAlgo,
    TaskLblExpectedHash,
    TaskLblActualHash,
    TaskLblSource,
    TaskLblNote,
    TaskLblError,
    TaskLblPriority,
    TaskLblConns,
    TaskLblSpeedLimit,
    TaskLblLog,
    TaskBtnCopyUrl,
    TaskBtnReveal,
    TaskBtnCopyLog,
    TaskBtnApplyClose,
    TaskBtnClose,
    TaskErrInvalidConns,
    TaskErrInvalidLimit,
    TaskCopiedMsg,

    // Compact Window
    CompactTitle,
    CompactSpeedLabel,
    CompactItemsFormat,
    CompactTipAdd,
    CompactTipStartAll,
    CompactTipPauseAll,
    CompactTipRestore,

    // About Dialog
    AboutTitle,
    AboutVersionPrefix,
    AboutDescription,
    AboutLicenseHeader,
    AboutLicenseBody,
    AboutOpenGithub,
    AboutClose,
    AboutGithubUrl,

    // Delete & Queue Import/Export & Clipboard Confirmations
    ConfirmTitle,
    ConfirmDeleteTask,
    ConfirmDeleteWithFile,

    ImportQueueTitle,
    ExportQueueTitle,
    QueueFileFilter,
    ImportSuccessFmt,
    ImportErrorTitle,
    ExportSuccessMsg,
    ExportErrorMsg,
    DropImportConfirm,

    ClipboardPromptTitle,
    ClipboardPromptBody,

    ErrTitle,
    InfoTitle,
    Browse,

    // Main window (Rust-style layout)
    TbTools,
    TipTools,
    SidebarCategories,
    StatusCountsFmt,
    StatusDblClickHint,
    StatusBtnCompact,
    StatusBtnTray,
    StatusBtnExit,
    DetailPreviewBtn,
    DetailSavedTo,
    DetailResumeLabel,
    DetailSegments,
    DetailYes,
    DetailNo,
    EmptyTitleFirst,
    EmptyTitleFiltered,
    EmptyBodyFirst,
    EmptyBodyFiltered,

    Count
};

class I18n {
public:
    [[nodiscard]] static Lang current() noexcept { return current_; }
    static void set_language(Lang lang) noexcept { current_ = lang; }
    static void toggle() noexcept {
        current_ = (current_ == Lang::ZhTw) ? Lang::En : Lang::ZhTw;
    }

    [[nodiscard]] static Lang from_code(std::string_view code) noexcept {
        if (code == "en" || code == "EN" || code == "en-US" || code == "en_US") {
            return Lang::En;
        }
        return Lang::ZhTw;
    }

    [[nodiscard]] static constexpr std::string_view to_code(Lang lang) noexcept {
        return (lang == Lang::En) ? "en" : "zh-TW";
    }

    [[nodiscard]] static std::wstring_view tr(StrKey key) noexcept {
        const auto idx = static_cast<std::size_t>(key);
        if (idx >= static_cast<std::size_t>(StrKey::Count)) return L"";
        return kTable[idx][static_cast<std::size_t>(current_)];
    }

    [[nodiscard]] static consteval bool validate_table() noexcept {
        for (const auto& entry : kTable) {
            if (entry[0].empty() || entry[1].empty()) return false;
        }
        return true;
    }

private:
    static inline Lang current_ = Lang::ZhTw;

    // One {ZhTw, En} row per StrKey, in enum order; the static_assert below fails the build
    // if a row is missing or extra.
    static constexpr std::wstring_view kTable[][2] = {
            // AppTitle
            {L"Downloader", L"Downloader"},

            // Top Menu Bar
            {L"檔案(&F)", L"&File"},
            {L"任務(&T)", L"&Task"},
            {L"佇列(&Q)", L"&Queue"},
            {L"檢視(&V)", L"&View"},
            {L"工具(&S)", L"&Tools"},
            {L"說明(&H)", L"&Help"},

            {L"新增下載...\tCtrl+N", L"Add Download...\tCtrl+N"},
            {L"貼上網址並新增...\tCtrl+Shift+V", L"Paste && Add...\tCtrl+Shift+V"},
            {L"匯入佇列 (JSON)...", L"Import Queue (JSON)..."},
            {L"匯出佇列 (JSON)...", L"Export Queue (JSON)..."},
            {L"最小化至系統匣", L"Minimize to Tray"},
            {L"結束", L"Exit"},

            {L"開始", L"Start"},
            {L"暫停", L"Pause"},
            {L"開始 / 暫停\tSpace", L"Start / Pause\tSpace"},
            {L"內容與紀錄...\tAlt+Enter", L"Properties && Log...\tAlt+Enter"},
            {L"開啟檔案", L"Open File"},
            {L"開啟檔案位置", L"Reveal in Explorer"},
            {L"複製網址", L"Copy URL"},
            {L"刪除任務\tDel", L"Delete Task\tDel"},
            {L"刪除任務與檔案\tShift+Del", L"Delete Task && File\tShift+Del"},

            {L"全部開始", L"Start All"},
            {L"全部暫停", L"Pause All"},
            {L"清除已完成", L"Clear Completed"},
            {L"限速模式", L"Speed Mode"},

            {L"精簡浮動視窗", L"Compact Floating Window"},
            {L"切換語言 (繁中 / EN)", L"Switch Language (EN / 繁中)"},

            {L"設定...\tCtrl+,", L"Settings...\tCtrl+,"},
            {L"註冊瀏覽器原生連線元件", L"Register Browser Native Host"},
            {L"移除瀏覽器原生連線元件", L"Unregister Browser Native Host"},

            {L"關於 Downloader C++...", L"About Downloader C++..."},

            // Toolbar labels & tooltips
            {L"新增", L"Add"},
            {L"開始", L"Start"},
            {L"暫停", L"Pause"},
            {L"全部開始", L"Start all"},
            {L"全部暫停", L"Pause all"},
            {L"刪除", L"Delete"},
            {L"清除已完成", L"Clear completed"},
            {L"設定", L"Settings"},

            {L"新增下載 (Ctrl+N)", L"Add Download (Ctrl+N)"},
            {L"開始所選任務", L"Start Selected Task"},
            {L"暫停所選任務", L"Pause Selected Task"},
            {L"開始全部任務", L"Start All Tasks"},
            {L"暫停全部任務", L"Pause All Tasks"},
            {L"刪除所選任務 (Del)", L"Delete Selected Task (Del)"},
            {L"清除已完成項目", L"Clear Completed Tasks"},
            {L"開啟設定視窗 (Ctrl+,)", L"Open Settings (Ctrl+,)"},

            {L"搜尋下載（名稱或網址）", L"Search downloads (name or URL)"},

            // Sidebar filters / categories
            {L"全部下載", L"All Downloads"},
            {L"進行中", L"Active"},
            {L"已完成", L"Completed"},
            {L"影片", L"Video"},
            {L"音樂", L"Music"},
            {L"壓縮檔", L"Archives"},
            {L"文件", L"Documents"},
            {L"程式", L"Programs"},
            {L"圖片", L"Images"},
            {L"其他", L"Other"},

            // ListView columns
            {L"名稱", L"Name"},
            {L"大小", L"Size"},
            {L"進度", L"Progress"},
            {L"速度", L"Speed"},
            {L"剩餘時間", L"ETA"},
            {L"狀態", L"Status"},
            {L"完整性", L"Integrity"},

            // Statuses & Integrity
            {L"排隊中", L"Queued"},
            {L"下載中", L"Downloading"},
            {L"已暫停", L"Paused"},
            {L"驗證中", L"Verifying"},
            {L"已完成", L"Completed"},
            {L"錯誤", L"Error"},

            {L"已驗證", L"Verified"},
            {L"驗證失敗", L"Failed"},
            {L"無校驗碼", L"No Checksum"},
            {L"未驗證", L"Unverified"},
            {L"驗證中...", L"Verifying..."},

            // Traffic modes, Priorities, Conflict policies
            {L"自訂", L"Custom"},
            {L"低速", L"Low"},
            {L"中速", L"Medium"},
            {L"高速 (不限)", L"High (Unlimited)"},

            {L"低", L"Low"},
            {L"一般", L"Normal"},
            {L"高", L"High"},

            {L"自動重新命名", L"Rename"},
            {L"覆寫既有檔案", L"Overwrite"},
            {L"跳過", L"Skip"},

            // Detail panel & Status bar
            {L"內容 / 紀錄", L"Properties / Log"},
            {L"開啟資料夾", L"Open Folder"},
            {L"複製網址", L"Copy URL"},
            {L"連線", L"Conn"},
            {L"優先權", L"Priority"},
            {L"限速", L"Limit"},
            {L"不限速", L"Unlimited"},
            {L"模式: ", L"Mode: "},

            // System Tray
            {L"還原主視窗", L"Restore Main Window"},
            {L"精簡浮動視窗", L"Compact Window"},
            {L"結束程式", L"Exit"},

            // Add Download Dialog
            {L"新增下載", L"Add Download"},
            {L"下載網址（可一次貼上多行 HTTP/HTTPS/FTP 網址）：",
             L"Download URLs (one per line, HTTP/HTTPS/FTP):"},
            {L"儲存資料夾：", L"Save folder:"},
            {L"瀏覽...", L"Browse..."},
            {L"連線數 (1-32)：", L"Connections (1-32):"},
            {L"單檔限速 (KB/s，0 = 不限)：", L"Speed limit (KB/s, 0 = unlimited):"},
            {L"優先權：", L"Priority:"},
            {L"檔名衝突處理：", L"File conflict:"},
            {L"校驗碼（選填，自動判斷 MD5 / SHA1 / SHA256 / SHA512 / BLAKE2b）：",
             L"Checksum (optional, auto-detects MD5 / SHA1 / SHA256 / SHA512 / BLAKE2b):"},
            {L"立即開始下載", L"Start immediately"},
            {L"進階 HTTP 選項（選填）", L"Advanced HTTP Options (optional)"},
            {L"Referer：", L"Referer:"},
            {L"User-Agent：", L"User-Agent:"},
            {L"Cookie：", L"Cookie:"},
            {L"備援鏡像網址（每行一個）：", L"Fallback mirrors (one per line):"},
            {L"確定新增", L"Add"},
            {L"取消", L"Cancel"},
            {L"請輸入至少一個有效的下載網址。", L"Please enter at least one valid URL."},
            {L"找不到有效的網址，請確認網址格式。",
             L"No valid URLs found. Please check the URL format."},
            {L"連線數必須介於 1 到 32 之間。", L"Connections must be between 1 and 32."},
            {L"限速必須為非負整數 (KB/s)。", L"Speed limit must be a non-negative integer (KB/s)."},
            {L"請指定有效的儲存資料夾。", L"Please specify a valid save folder."},
            {L"部分或全部項目新增失敗：", L"Failed to add one or more downloads:"},
            {L"校驗碼格式無效（支援 MD5 / SHA1 / SHA256 / SHA512 或 algo:hex）。",
             L"Invalid checksum format (expected MD5 / SHA1 / SHA256 / SHA512 or algo:hex)."},
            {L"備援鏡像網址格式無效。", L"One or more fallback mirror URLs are invalid."},

            // Settings Dialog
            {L"設定", L"Settings"},
            {L"一般與儲存", L"General && Storage"},
            {L"頻寬、代理與排程", L"Bandwidth, Proxy && Schedule"},
            {L"自動化與瀏覽器", L"Automation && Browser"},
            {L"儲存設定", L"Save"},
            {L"取消", L"Cancel"},
            {L"設定驗證失敗", L"Invalid Settings"},

            {L"介面語言：", L"Language:"},
            {L"繁體中文 (zh-TW)", L"Traditional Chinese (zh-TW)"},
            {L"English (en)", L"English (en)"},
            {L"預設下載資料夾：", L"Default download folder:"},
            {L"依檔案類型自動建立分類子資料夾", L"Organize downloads into category subfolders"},
            {L"檔名衝突原則：", L"Conflict policy:"},
            {L"同時下載任務數 (1-16)：", L"Max concurrent tasks (1-16):"},
            {L"預設每任務連線數 (1-32)：", L"Connections per task (1-32):"},
            {L"失敗自動重試次數：", L"Automatic retries:"},
            {L"下載完成後自動驗證校驗碼", L"Auto-verify checksums on completion"},
            {L"開機時自動啟動", L"Launch at Windows login"},

            {L"全域限速模式：", L"Traffic mode:"},
            {L"低速預設值 (KB/s)：", L"Low preset (KB/s):"},
            {L"中速預設值 (KB/s)：", L"Medium preset (KB/s):"},
            {L"高速預設值 (KB/s，0=不限)：", L"High preset (KB/s, 0=unlimited):"},
            {L"自訂全域限速 (KB/s，0=不限)：", L"Custom global limit (KB/s, 0=unlimited):"},
            {L"單一任務限速 (KB/s，0=不限)：", L"Per-download limit (KB/s, 0=unlimited):"},
            {L"HTTP / HTTPS 代理網址：", L"HTTP / HTTPS Proxy URL:"},
            {L"啟用排程下載時段", L"Enable download schedule"},
            {L"開始時間 (HH:MM)：", L"Start time (HH:MM):"},
            {L"停止時間 (HH:MM)：", L"Stop time (HH:MM):"},
            {L"提示：所有速度值單位皆為 KB/s（1024 bytes/s），0 代表不限速。",
             L"Note: All speed limits are in KB/s (1024 bytes/s); 0 means unlimited."},

            {L"監視剪貼簿中的下載網址", L"Watch clipboard for download URLs"},
            {L"偵測到剪貼簿網址時自動加入下載", L"Auto-download URLs detected in clipboard"},
            {L"啟用遠端控制 HTTP API", L"Enable Remote Control HTTP API"},
            {L"監聽位址 (host:port)：", L"Bind address (host:port):"},
            {L"API 驗證權杖 (16-512 字元)：", L"Auth token (16-512 chars):"},
            {L"瀏覽器 Native Messaging 擴充連線狀態",
             L"Browser Native Messaging Host Registration"},
            {L"已註冊", L"Registered"},
            {L"未註冊", L"Not registered"},
            {L"註冊瀏覽器擴充功能", L"Register Browser Host"},
            {L"移除註冊", L"Unregister"},
            {L"已為 Chrome / Brave / Edge / Chromium 註冊 Native Messaging Host。",
             L"Native Messaging Host registered for Chrome / Brave / Edge / Chromium."},
            {L"已移除所有瀏覽器 Native Messaging Host 註冊。",
             L"Native Messaging Host unregistered from browsers."},
            {L"註冊瀏覽器元件失敗：", L"Browser registration failed: "},
            {L"移除瀏覽器元件失敗：", L"Browser unregistration failed: "},
            {L"請指定預設下載資料夾。", L"Please specify a default download folder."},
            {L"同時下載任務數必須介於 1 到 16 之間。",
             L"Max concurrent tasks must be between 1 and 16."},
            {L"失敗重試次數必須為非負整數。",
             L"Automatic retries must be a non-negative integer."},
            {L"排程時間格式無效（請使用 24 小時制 HH:MM，例如 02:00）。",
             L"Invalid schedule time format (expected 24-hour HH:MM, e.g. 02:00)."},
            {L"遠端監聽位址格式必須為 host:port（例如 127.0.0.1:8765）。",
             L"Remote bind address must be host:port (e.g. 127.0.0.1:8765)."},
            {L"遠端驗證權杖必須為 16 至 512 個可見 ASCII 字元。",
             L"Remote auth token must be 16-512 visible ASCII characters."},
            {L"無法啟動遠端控制 HTTP API：", L"Could not start the Remote Control HTTP API: "},
            {L"模組", L"Modules"},
            {L"啟用模組（已核准的模組才會執行）", L"Enable modules (only approved modules run)"},
            {L"模組 ID", L"Module ID"},
            {L"版本", L"Version"},
            {L"狀態", L"Status"},
            {L"module.json SHA-256", L"module.json SHA-256"},
            {L"核准…", L"Approve…"},
            {L"撤銷核准", L"Revoke"},
            {L"開啟模組資料夾", L"Open modules folder"},
            {L"模組放在 <資料夾>\\<id>\\module.json。核准會記錄該檔案的 SHA-256，之後任何修改都會停用該模組。",
             L"Modules live in <folder>\\<id>\\module.json. An approval records that file's SHA-256; any later edit disables the module."},
            {L"內建", L"Built-in"},
            {L"已核准", L"Approved"},
            {L"未核准", L"Not approved"},
            {L"錯誤：", L"Error: "},
            {L"確定要核准此模組嗎？核准後它會以你的權限執行下列程式：\n\n",
             L"Approve this module? Once approved it runs this program with your permissions:\n\n"},
            {L"請先在清單中選取一個模組。", L"Select a module in the list first."},

            // Task Properties & Log Dialog
            {L"任務內容與紀錄", L"Task Properties & Log"},
            {L"檔案名稱：", L"File name:"},
            {L"下載網址：", L"URL:"},
            {L"儲存路徑：", L"Save path:"},
            {L"目前狀態：", L"Status:"},
            {L"檔案分類：", L"Category:"},
            {L"斷點續傳：", L"Resumable:"},
            {L"支援", L"Supported"},
            {L"不支援", L"Not supported"},
            {L"下載進度：", L"Progress:"},
            {L"校驗狀態：", L"Integrity:"},
            {L"雜湊演算法：", L"Algorithm:"},
            {L"預期雜湊值：", L"Expected:"},
            {L"實際雜湊值：", L"Actual:"},
            {L"校驗來源：", L"Source:"},
            {L"校驗備註：", L"Note:"},
            {L"錯誤訊息：", L"Error:"},
            {L"優先權：", L"Priority:"},
            {L"連線數 (1-32)：", L"Connections (1-32):"},
            {L"限速 (KB/s，0=不限)：", L"Speed limit (KB/s, 0=unlimited):"},
            {L"活動紀錄：", L"Activity log:"},
            {L"複製網址", L"Copy URL"},
            {L"定位檔案", L"Reveal File"},
            {L"複製紀錄", L"Copy Log"},
            {L"套用並關閉", L"Apply && Close"},
            {L"關閉", L"Close"},
            {L"連線數必須介於 1 到 32 之間。", L"Connections must be between 1 and 32."},
            {L"限速必須為非負整數 (KB/s)。", L"Speed limit must be a non-negative integer (KB/s)."},
            {L"已複製到剪貼簿。", L"Copied to clipboard."},

            // Compact Window
            {L"Downloader 精簡視窗", L"Downloader Compact"},
            {L"即時總速度", L"Total Speed"},
            {L"%zu 個進行中 · %zu 個已完成 · 共 %zu 項",
             L"%zu active · %zu done · %zu total"},
            {L"新增下載", L"Add Download"},
            {L"全部開始", L"Start All"},
            {L"全部暫停", L"Pause All"},
            {L"還原主視窗", L"Restore Main Window"},

            // About Dialog
            {L"關於 Downloader C++", L"About Downloader C++"},
            {L"版本 ", L"Version "},
            {L"現代化 C++20 原生 Win32 高速多線程下載管理器，內建分段續傳、校驗碼驗證、限速排程與瀏覽器擴充整合。",
             L"Modern C++20 native Win32 multi-connection download manager with segmented resume, checksum verification, bandwidth scheduling, and browser extension integration."},
            {L"授權條款聲明", L"License Notice"},
            {L"個人與非商業用途免費使用。商業使用須事先取得書面商業授權。",
             L"Free for personal, non-commercial use. Commercial use requires a prior paid written license."},
            {L"開啟 GitHub 專案首頁", L"Open GitHub Repository"},
            {L"關閉", L"Close"},
            {L"https://github.com/urfox101/downloader-cpp",
             L"https://github.com/urfox101/downloader-cpp"},

            // Delete & Queue Import/Export & Clipboard Confirmations
            {L"確認操作", L"Confirm"},
            {L"確定要從清單中刪除此下載任務？（已下載檔案將保留於磁碟）",
             L"Remove the selected task from the list? (Files on disk will be kept.)"},
            {L"確定要刪除此任務並同時永久刪除磁碟上的檔案？",
             L"Delete the selected task AND permanently remove its file(s) from disk?"},

            {L"匯入下載佇列 (JSON)", L"Import Download Queue (JSON)"},
            {L"匯出下載佇列 (JSON)", L"Export Download Queue (JSON)"},
            {L"JSON 佇列檔案 (*.json)|*.json|所有檔案 (*.*)|*.*",
             L"JSON Queue Files (*.json)|*.json|All Files (*.*)|*.*"},
            {L"已匯入 %zu 個任務（略過 %zu 個項目）。",
             L"Imported %zu task(s) (%zu skipped)."},
            {L"匯入失敗", L"Import Failed"},
            {L"已成功匯出下載佇列。", L"Download queue exported successfully."},
            {L"匯出下載佇列失敗。", L"Failed to export download queue."},
            {L"偵測到拖放的 JSON 佇列檔案，是否立即匯入？",
             L"Detected a dropped JSON queue file. Import tasks now?"},

            {L"剪貼簿下載連結", L"Clipboard URL Detected"},
            {L"在剪貼簿中偵測到下載網址：\n\n%s\n\n是否新增至下載清單？",
             L"Detected URL in clipboard:\n\n%s\n\nAdd to download queue?"},

            // Common
            {L"錯誤", L"Error"},
            {L"資訊", L"Information"},
            {L"瀏覽...", L"Browse..."},

            // Main window (Rust-style layout)
            {L"工具", L"Tools"},
            {L"工具選單：匯入/匯出佇列、瀏覽器整合、語言與關於",
             L"Tools: import/export queue, browser integration, language and about"},
            {L"分類", L"Categories"},
            {L"共 %zu 個下載，%zu 個進行中", L"%zu downloads, %zu active"},
            {L"雙擊已完成的下載以定位檔案。", L"Double-click a completed download to locate its file."},
            {L"精簡視窗", L"Compact window"},
            {L"縮小至系統匣", L"Minimize to tray"},
            {L"退出", L"Exit"},
            {L"預覽", L"Preview"},
            {L"儲存至", L"Saved to"},
            {L"續傳支援", L"Resume support"},
            {L"分段", L"Segments"},
            {L"是", L"Yes"},
            {L"否", L"No"},
            {L"從這裡開始下載", L"Your downloads start here"},
            {L"此檢視中沒有下載", L"No downloads in this view"},
            {L"新增連結，或連接瀏覽器把下載送到這裡。",
             L"Add a link, or connect your browser to send downloads here."},
            {L"換個搜尋詞或分類，或回到全部下載。",
             L"Try another search or category, or return to all downloads."},
        };
    static_assert(std::size(kTable) == static_cast<std::size_t>(StrKey::Count),
                  "kTable needs exactly one row per StrKey");
};

// Localised display text for a task status and for a verification state ("—" when there is none).
[[nodiscard]] inline std::wstring_view status_label(dlcore::Status st) noexcept {
    switch (st) {
        case dlcore::Status::Queued: return I18n::tr(StrKey::StatusQueued);
        case dlcore::Status::Downloading: return I18n::tr(StrKey::StatusDownloading);
        case dlcore::Status::Paused: return I18n::tr(StrKey::StatusPaused);
        case dlcore::Status::Verifying: return I18n::tr(StrKey::StatusVerifying);
        case dlcore::Status::Completed: return I18n::tr(StrKey::StatusCompleted);
        case dlcore::Status::Error: return I18n::tr(StrKey::StatusError);
    }
    return L"—";
}

[[nodiscard]] inline std::wstring_view verify_state_label(dlcore::VerifyState v) noexcept {
    switch (v) {
        case dlcore::VerifyState::Verifying: return I18n::tr(StrKey::VerifyRunning);
        case dlcore::VerifyState::Verified: return I18n::tr(StrKey::VerifyVerified);
        case dlcore::VerifyState::Failed: return I18n::tr(StrKey::VerifyFailed);
        case dlcore::VerifyState::NoChecksum: return I18n::tr(StrKey::VerifyNone);
        case dlcore::VerifyState::Unverified: return I18n::tr(StrKey::VerifyUnverified);
    }
    return L"—";
}

[[nodiscard]] inline std::wstring_view verify_label(
    const std::optional<dlcore::Verification>& v) noexcept {
    if (!v) return L"—";
    return verify_state_label(v->state);
}

static_assert(I18n::validate_table(), "All I18n StrKey entries must have non-empty ZhTw and En strings");

}  // namespace dl::ui
