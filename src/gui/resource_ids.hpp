#pragma once

// Win32 resource identifiers (shared with app.rc / windres)
#define IDI_APP_ICON 101

#define IDR_SVG_APP 3001
#define IDR_SVG_ADD 3002
#define IDR_SVG_START 3003
#define IDR_SVG_PAUSE 3004
#define IDR_SVG_START_ALL 3005
#define IDR_SVG_PAUSE_ALL 3006
#define IDR_SVG_DELETE 3007
#define IDR_SVG_CLEAR 3008
#define IDR_SVG_SETTINGS 3009
#define IDR_SVG_COMPACT 3010
#define IDR_SVG_LANGUAGE 3011
#define IDR_SVG_IMPORT_QUEUE 3012
#define IDR_SVG_EXPORT_QUEUE 3013
#define IDR_SVG_FOLDER 3014
#define IDR_SVG_INFO 3015
#define IDR_SVG_SEARCH 3016
#define IDR_SVG_SPEED 3017
#define IDR_SVG_CAT_ALL 3018
#define IDR_SVG_CAT_ACTIVE 3019
#define IDR_SVG_CAT_COMPLETED 3020
#define IDR_SVG_CAT_VIDEO 3021
#define IDR_SVG_CAT_MUSIC 3022
#define IDR_SVG_CAT_ARCHIVES 3023
#define IDR_SVG_CAT_DOCUMENTS 3024
#define IDR_SVG_CAT_PROGRAMS 3025
#define IDR_SVG_CAT_IMAGES 3026
#define IDR_SVG_CAT_OTHER 3027
#define IDR_SVG_STATUS_QUEUED 3028
#define IDR_SVG_STATUS_DOWNLOADING 3029
#define IDR_SVG_STATUS_PAUSED 3030
#define IDR_SVG_STATUS_VERIFYING 3031
#define IDR_SVG_STATUS_COMPLETED 3032
#define IDR_SVG_STATUS_ERROR 3033
#define IDR_SVG_SHIELD_CHECK 3034
#define IDR_SVG_SHIELD_FAIL 3035

#ifndef RC_INVOKED

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <array>
#include <cstdint>

namespace dl::ui {

inline constexpr UINT WM_APP_REFRESH = WM_APP + 1;
inline constexpr UINT WM_APP_IPC_COMMAND = WM_APP + 2;
inline constexpr UINT WM_APP_TRAY_CALLBACK = WM_APP + 3;

inline constexpr UINT_PTR TIMER_UI_TICK = 1;

enum class IconId : std::uint16_t {
    App = IDR_SVG_APP,
    Add = IDR_SVG_ADD,
    Start = IDR_SVG_START,
    Pause = IDR_SVG_PAUSE,
    StartAll = IDR_SVG_START_ALL,
    PauseAll = IDR_SVG_PAUSE_ALL,
    Delete = IDR_SVG_DELETE,
    Clear = IDR_SVG_CLEAR,
    Settings = IDR_SVG_SETTINGS,
    Compact = IDR_SVG_COMPACT,
    Language = IDR_SVG_LANGUAGE,
    ImportQueue = IDR_SVG_IMPORT_QUEUE,
    ExportQueue = IDR_SVG_EXPORT_QUEUE,
    Folder = IDR_SVG_FOLDER,
    Info = IDR_SVG_INFO,
    Search = IDR_SVG_SEARCH,
    Speed = IDR_SVG_SPEED,
    CatAll = IDR_SVG_CAT_ALL,
    CatActive = IDR_SVG_CAT_ACTIVE,
    CatCompleted = IDR_SVG_CAT_COMPLETED,
    CatVideo = IDR_SVG_CAT_VIDEO,
    CatMusic = IDR_SVG_CAT_MUSIC,
    CatArchives = IDR_SVG_CAT_ARCHIVES,
    CatDocuments = IDR_SVG_CAT_DOCUMENTS,
    CatPrograms = IDR_SVG_CAT_PROGRAMS,
    CatImages = IDR_SVG_CAT_IMAGES,
    CatOther = IDR_SVG_CAT_OTHER,
    StatusQueued = IDR_SVG_STATUS_QUEUED,
    StatusDownloading = IDR_SVG_STATUS_DOWNLOADING,
    StatusPaused = IDR_SVG_STATUS_PAUSED,
    StatusVerifying = IDR_SVG_STATUS_VERIFYING,
    StatusCompleted = IDR_SVG_STATUS_COMPLETED,
    StatusError = IDR_SVG_STATUS_ERROR,
    ShieldCheck = IDR_SVG_SHIELD_CHECK,
    ShieldFail = IDR_SVG_SHIELD_FAIL,
};

inline constexpr std::array<IconId, 35> kAllIconIds = {
    IconId::App,
    IconId::Add,
    IconId::Start,
    IconId::Pause,
    IconId::StartAll,
    IconId::PauseAll,
    IconId::Delete,
    IconId::Clear,
    IconId::Settings,
    IconId::Compact,
    IconId::Language,
    IconId::ImportQueue,
    IconId::ExportQueue,
    IconId::Folder,
    IconId::Info,
    IconId::Search,
    IconId::Speed,
    IconId::CatAll,
    IconId::CatActive,
    IconId::CatCompleted,
    IconId::CatVideo,
    IconId::CatMusic,
    IconId::CatArchives,
    IconId::CatDocuments,
    IconId::CatPrograms,
    IconId::CatImages,
    IconId::CatOther,
    IconId::StatusQueued,
    IconId::StatusDownloading,
    IconId::StatusPaused,
    IconId::StatusVerifying,
    IconId::StatusCompleted,
    IconId::StatusError,
    IconId::ShieldCheck,
    IconId::ShieldFail,
};

enum ControlId : int {
    IDC_TOOLBAR = 1010,
    IDC_TOTAL_SPEED = 1011,
    IDC_SIDEBAR_LIST = 1020,
    IDC_SEARCH_EDIT = 1030,
    IDC_SEARCH_ICON = 1031,
    IDC_DOWNLOAD_LIST = 1040,
    IDC_DETAIL_NAME = 1051,
    IDC_DETAIL_URL = 1052,
    IDC_DETAIL_META = 1053,
    IDC_DETAIL_SEGBAR = 1054,
    IDC_BTN_DETAIL_PROPS = 1055,
    IDC_BTN_DETAIL_FOLDER = 1056,
    IDC_BTN_DETAIL_COPY_URL = 1057,
    IDC_STATUS_BAR = 1070,
    IDC_BTN_ADD = 1101,
    IDC_BTN_START = 1102,
    IDC_BTN_PAUSE = 1103,
    IDC_BTN_START_ALL = 1104,
    IDC_BTN_PAUSE_ALL = 1105,
    IDC_BTN_DELETE = 1106,
    IDC_BTN_CLEAR = 1107,
    IDC_BTN_SETTINGS = 1108,
    IDC_BTN_COMPACT = 1109,
    IDC_BTN_LANG = 1110,
};

enum CommandId : WORD {
    IDM_ADD = 2001,
    IDM_PASTE_ADD = 2002,
    IDM_START = 2003,
    IDM_PAUSE = 2004,
    IDM_TOGGLE_START = 2005,
    IDM_START_ALL = 2006,
    IDM_PAUSE_ALL = 2007,
    IDM_DELETE = 2008,
    IDM_CLEAR_COMPLETED = 2009,
    IDM_SETTINGS = 2010,
    IDM_COMPACT = 2011,
    IDM_MINIMIZE_TRAY = 2012,
    IDM_EXIT = 2013,
    IDM_IMPORT_QUEUE = 2014,
    IDM_EXPORT_QUEUE = 2015,
    IDM_DELETE_WITH_FILE = 2016,
    IDM_OPEN_FILE = 2017,
    IDM_TASK_PROPERTIES = 2018,
    IDM_RESTART_TASK = 2019,
    IDM_FOCUS_SEARCH = 2020,
    IDM_OPEN_FOLDER = 2031,
    IDM_COPY_URL = 2032,
    IDM_TOGGLE_LANG = 2033,
    IDM_REGISTER_BROWSER = 2034,
    IDM_UNREGISTER_BROWSER = 2035,
    IDM_TRAFFIC_CUSTOM = 2040,
    IDM_TRAFFIC_LOW = 2041,
    IDM_TRAFFIC_MEDIUM = 2042,
    IDM_TRAFFIC_HIGH = 2043,
    IDM_ABOUT = 2050,
    IDM_TRAY_RESTORE = 2101,
    IDM_TRAY_COMPACT = 2102,
    IDM_TRAY_EXIT = 2103,
};

enum ListColumn : int {
    COL_NAME = 0,
    COL_SIZE,
    COL_PROGRESS,
    COL_SPEED,
    COL_ETA,
    COL_STATUS,
    COL_INTEGRITY,
    COL_COUNT
};

enum SidebarFilter : int {
    FILTER_ALL = 0,
    FILTER_ACTIVE,
    FILTER_COMPLETED,
    FILTER_VIDEO,
    FILTER_MUSIC,
    FILTER_ARCHIVES,
    FILTER_DOCUMENTS,
    FILTER_PROGRAMS,
    FILTER_IMAGES,
    FILTER_OTHER,
    FILTER_COUNT
};

}  // namespace dl::ui

#endif  // RC_INVOKED
